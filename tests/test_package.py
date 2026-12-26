# SYNWAVE - tests/test_package.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
"""The installable package of each processor, with stand-ins for the built programs."""
import contextlib
import io
import re
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import make_package  # noqa: E402


def elf(machine: int) -> bytes:
    return b"\x7fELF\x02" + bytes(13) + machine.to_bytes(2, "little") + bytes(44)


class PackageTest(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.work = Path(folder.name)

    def pack(self, arch: str, machine: int) -> Path:
        for name in make_package.PROGRAMS:
            (self.work / name).write_bytes(elf(machine))
        with contextlib.redirect_stdout(io.StringIO()):
            make_package.main(["--build", str(self.work), "--out", str(self.work / arch), "--arch", arch])
        (package,) = (self.work / arch).iterdir()
        return package

    def test_each_processor_has_its_own_name_and_the_programs_run(self) -> None:
        for arch, machine, suffix in (("arm64", 0xB7, ".tgz"), ("amd64", 0x3E, "-amd64.tgz")):
            package = self.pack(arch, machine)
            self.assertRegex(package.name, r"^synwave-%s-[0-9.]+%s$" % (make_package.PART, re.escape(suffix)))
            with tarfile.open(package) as tar:
                modes = {item.name: item.mode for item in tar}
            self.assertIn("VERSION", modes)
            for name in make_package.PROGRAMS:
                self.assertEqual(modes[name], 0o755)

    def test_the_same_sources_give_the_same_package(self) -> None:
        first = self.pack("arm64", 0xB7).read_bytes()
        self.assertEqual(self.pack("arm64", 0xB7).read_bytes(), first)

    def test_a_program_of_another_processor_is_refused(self) -> None:
        with self.assertRaisesRegex(SystemExit, "not a program for arm64"):
            self.pack("arm64", 0x3E)

    def test_the_package_has_every_file_its_installer_copies(self) -> None:
        script = (ROOT / "tools" / "install_stations.sh").read_text(encoding="utf-8")
        copied = re.search(r"^for name in (.+); do$", script, flags=re.MULTILINE).group(1).split()
        with tarfile.open(self.pack("arm64", 0xB7)) as tar:
            names = set(tar.getnames())
        self.assertEqual(set(copied) - names, set())
        self.assertLessEqual({"install_stations.sh", "stations.example.json"}, names)


if __name__ == "__main__":
    unittest.main()
