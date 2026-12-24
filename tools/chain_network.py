# =============================================================================
# SYNWAVE - tools/chain_network.py
# Copyright (C) 2026 JuanenRac (Electro Hobby 3D) <electrohobby3d@gmail.com>
# GPL-3.0-or-later - see LICENSE
# =============================================================================
"""The network settings of a DAB chain as one object, and the keys of synwave-muxd they stand for: ZeroMQ encoder inputs,
further EDI destinations and live changes of the multiplex. Used by the chain service and the station service. Everything
is off unless written."""
from __future__ import annotations

import re

DESTINATIONS_MAX = 16
FEC_MAX = 5
FIELDS = ("zmq_enabled", "watch_multiplex", "inputs", "destinations")
_TRUE = ("on", "true", "yes", "1")


class NetworkError(ValueError):
    """Refused; `field` names what is wrong, `code` why."""

    def __init__(self, field: str, message: str, code: str = "invalid"):
        super().__init__(f"{field}: {message}")
        self.field, self.code, self.params = field, code, {}


def empty() -> dict:
    return {"zmq_enabled": False, "watch_multiplex": False, "inputs": [], "destinations": []}


def address(text) -> bool:
    """An IPv4 address as four numbers; synwave-muxd takes no names."""
    if not isinstance(text, str):
        return False
    parts = text.split(".")
    return len(parts) == 4 and all(re.fullmatch(r"0|[1-9][0-9]{0,2}", part) and int(part) <= 255 for part in parts)


def _number(value, low: int, high: int, field: str, code: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not low <= value <= high:
        raise NetworkError(field, f"a whole number from {low} to {high}", code)
    return value


def _flag(data: dict, field: str, default: bool = False) -> bool:
    value = data.get(field, default)
    if not isinstance(value, bool):
        raise NetworkError(field, "true or false", "boolean")
    return value


def _entries(data: dict, field: str, keys: tuple) -> list:
    value = data.get(field, [])
    if not isinstance(value, list) or len(value) > 64 or not all(isinstance(item, dict) and not set(item) - set(keys) for item in value):
        raise NetworkError(field, "a list of " + ", ".join(keys), "list")
    return value


def parse(value) -> dict:
    """The whole object from what a person wrote, checked."""
    if not isinstance(value, dict) or set(value) - set(FIELDS):
        raise NetworkError("network", "an object with " + ", ".join(FIELDS), "object")
    found = {**empty(), "zmq_enabled": _flag(value, "zmq_enabled"), "watch_multiplex": _flag(value, "watch_multiplex")}
    listening: set = set()
    for item in _entries(value, "inputs", ("subchannel", "address", "port")):
        subchannel = _number(item.get("subchannel"), 0, 63, "subchannel", "subchannel")
        if not address(item.get("address")):
            raise NetworkError("address", "an IPv4 address", "address")
        port = _number(item.get("port"), 1, 65535, "port", "port")
        if port in listening or any(other["subchannel"] == subchannel for other in found["inputs"]):
            raise NetworkError("port", "one port and one input for each sub-channel", "port_repeated")
        listening.add(port)
        found["inputs"].append({"subchannel": subchannel, "address": item["address"], "port": port})
    for item in _entries(value, "destinations", ("id", "kind", "address", "port", "pft", "fec", "enabled")):
        ident = _number(item.get("id"), 1, DESTINATIONS_MAX, "destination", "destination")
        kind = item.get("kind")
        if kind not in ("udp", "tcp"):
            raise NetworkError("kind", "udp or tcp", "kind")
        if not address(item.get("address")):
            raise NetworkError("address", "an IPv4 address", "address")
        port = _number(item.get("port"), 1, 65535, "port", "port")
        pft, fec = _flag(item, "pft"), item.get("fec")
        if fec is not None:
            fec = _number(fec, 0, FEC_MAX, "fec", "fec")
        if (kind == "tcp" and (pft or fec is not None)) or (fec is not None and not pft):
            raise NetworkError("fec", "PFT and FEC go with UDP, and FEC with PFT", "fec")
        if any(other["id"] == ident for other in found["destinations"]):
            raise NetworkError("destination", f"{ident} is used twice", "destination")
        found["destinations"].append({"id": ident, "kind": kind, "address": item["address"], "port": port, "pft": pft,
                                      "fec": fec, "enabled": _flag(item, "enabled")})
    found["inputs"].sort(key=lambda item: item["subchannel"])
    found["destinations"].sort(key=lambda item: item["id"])
    return found


def is_network_key(key: str) -> bool:
    """A key of synwave-muxd (without "mux.") that the object stands for."""
    return key in ("zmq_enabled", "watch_multiplex") or key.startswith("destination.")


def mux_settings(network: dict) -> dict:
    """The keys of synwave-muxd, in the order they are written; the inputs are sources and are not among them."""
    found = {"zmq_enabled": "on" if network["zmq_enabled"] else "off",
             "watch_multiplex": "on" if network["watch_multiplex"] else "off"}
    for item in network["destinations"]:
        protection = (" pft" + ("" if item["fec"] is None else f" fec={item['fec']}")) if item["pft"] else ""
        found[f"destination.{item['id']}"] = f"{item['kind']}:{item['address']}:{item['port']}{protection}"
        found[f"destination.{item['id']}.enabled"] = "on" if item["enabled"] else "off"
    return found


def from_settings(settings: dict, sources: dict) -> dict:
    """The object that the keys and the sources of a chain stand for; synwave-muxd checks what is not understood here."""
    found = empty()
    for key in ("zmq_enabled", "watch_multiplex"):
        found[key] = settings.get(key, "off").lower() in _TRUE
    for ident, (kind, name) in sorted(sources.items()):
        if kind == "zmq":
            host, _, port = name.rpartition(":")
            if port.isdigit():
                found["inputs"].append({"subchannel": ident, "address": host, "port": int(port)})
    for ident in range(1, DESTINATIONS_MAX + 1):
        words = settings.get(f"destination.{ident}", "").split()
        parts = words[0].split(":") if words else []
        if len(parts) != 3 or not parts[2].isdigit():
            continue
        fec = next((int(word[4:]) for word in words[1:] if word.startswith("fec=") and word[4:].isdigit()), None)
        found["destinations"].append({"id": ident, "kind": parts[0], "address": parts[1], "port": int(parts[2]),
                                      "pft": "pft" in words[1:], "fec": fec,
                                      "enabled": settings.get(f"destination.{ident}.enabled", "off").lower() in _TRUE})
    return found
