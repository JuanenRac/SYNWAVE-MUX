# Changelog

All notable changes to this project are documented here.

## [Unreleased]

### Added

- Model of the FM stereo composite (MPX) in `include/synwave/mpx.hpp`: left and right audio, 19 kHz pilot, 38 kHz suppressed-carrier difference signal and RDS on 57 kHz locked to the pilot, with a configurable reference deviation (75 kHz at most).
- Basic RDS generator and reader in `include/synwave/rds.hpp`: 26-bit blocks with check words and offset words, differential coding at 1187.5 bit/s, groups 0A (program service name) and 2A (radio text), and a decoder that finds block boundaries and drops groups with a bad block.
- Configuration text for the composite and the RDS data (`include/synwave/mpx_config.hpp`, example in `docs/examples/mux.conf`): sample rate, reference deviation, stereo, audio, pilot and RDS levels, program identification, name, radio text, program type and flags. The defaults are conservative (RDS off) and the levels are validated (pilot 8 to 10 %, total at most the full composite).
- Host tests on synthetic signals: pilot level, stereo separation (60 dB or better), RDS level, groups read back without error from two seconds of composite, largest deviation never above 75 kHz, offset words against the published syndrome table, configuration parsing and limits. Nothing is measured on a transmitter.

### Changed

- README in eight languages: what the repository holds today (the FM composite and the RDS generator) and its features marked as started.
- The name and e-mail of the author are now in the file headers and in an author section of the README in the eight languages.
- README (eight languages): SYNWAVE-UPDATER added to the related repositories.
- The workflows use the newer pinned versions of the actions they call.

## [0.0.1]

- Repository skeleton: Check of a planned frequency against the FM and DAB target bands; tests.
