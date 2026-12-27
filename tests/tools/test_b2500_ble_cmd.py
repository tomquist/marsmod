"""tools/b2500_ble_cmd.py against a stand-in for bleak: how it writes and where
it listens has to follow the characteristics' properties."""
import argparse
import asyncio
import importlib.util
from pathlib import Path
import sys
import types

import pytest

TOOL = Path(__file__).parents[2] / "tools" / "b2500_ble_cmd.py"
HAME = ["write-without-response", "notify"]


class Char:
    def __init__(self, uuid, properties):
        self.uuid, self.properties = uuid, properties


class Client:
    """A device that refuses what a characteristic doesn't support, as a real
    one does, and answers every command with `reply` on `reply_on`."""

    chars: dict = {}
    reply_on = "ff02"
    writes: list = []

    def __init__(self, _device):
        self.callbacks = {}
        self.services = self

    async def __aenter__(self):
        return self

    async def __aexit__(self, *_):
        return False

    def get_characteristic(self, uuid):
        return self.chars.get(uuid[4:8])

    async def start_notify(self, char, callback):
        assert {"notify", "indicate"} & set(char.properties)
        self.callbacks[char.uuid] = callback

    async def write_gatt_char(self, char, data, response):
        assert ("write" if response else "write-without-response") in char.properties
        self.writes.append((char.uuid, bytes(data), response))
        if self.reply_on in self.callbacks:
            self.callbacks[self.reply_on](None, bytearray(b"\x73\x0f\x23\x04type=HME-1\x00"))


class Scanner:
    @staticmethod
    async def find_device_by_name(_name, timeout):
        return types.SimpleNamespace(address="test")


@pytest.fixture
def tool(monkeypatch):
    bleak = types.ModuleType("bleak")
    bleak.BleakClient, bleak.BleakScanner = Client, Scanner
    monkeypatch.setitem(sys.modules, "bleak", bleak)
    spec = importlib.util.spec_from_file_location("b2500_ble_cmd", TOOL)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def run(tool, monkeypatch, ff01, ff02, reply_on="ff02"):
    chars = {n: Char(n, p) for n, p in (("ff01", ff01), ("ff02", ff02)) if p is not None}
    monkeypatch.setattr(Client, "chars", chars)
    monkeypatch.setattr(Client, "reply_on", reply_on)
    monkeypatch.setattr(Client, "writes", [])
    args = argparse.Namespace(name="HM_SENSOR_1a2b", cmd="0x04", payload="", payload_hex="01", scan=0, wait=0)
    return asyncio.run(tool.main(args)), Client.writes


def test_frame(tool):
    assert tool.frame(0x04, b"\x01").hex() == "730623040153"


@pytest.mark.parametrize("ff01, response", [
    (HAME, False),                                      # CT001 and Hame's module elsewhere
    (["write"], True),                                  # Quectel's own firmware
    (["read", "write", "write-without-response"], False),
])
def test_write_mode(tool, monkeypatch, capsys, ff01, response):
    code, writes = run(tool, monkeypatch, ff01, ["notify"])
    assert code == 0
    assert writes == [("ff01", bytes.fromhex("730623040153"), response)]
    assert "<- ff02" in capsys.readouterr().out


def test_reply_on_ff01(tool, monkeypatch, capsys):
    assert run(tool, monkeypatch, HAME, HAME, reply_on="ff01")[0] == 0
    out = capsys.readouterr().out
    assert "<- ff01" in out and "type=HME-1" in out


@pytest.mark.parametrize("ff01, ff02, message", [
    (["notify"], HAME, "not writable"),
    (None, HAME, "no characteristic ff01"),
    (HAME, None, "no characteristic ff02"),
])
def test_unusable_device(tool, monkeypatch, capsys, ff01, ff02, message):
    code, writes = run(tool, monkeypatch, ff01, ff02)
    assert (code, writes) == (1, [])
    assert message in capsys.readouterr().out
