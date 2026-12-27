"""Builds the device tables with g++ and talks to them (tables_cli.cpp)."""
import importlib.util
import json
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
COMPONENT = HERE.parents[1] / "components" / "hame_auto"
FILES = ["b2500", "venus", "venus_mini", "jupiter", "inverter", "meters"]


def load():
    """table.py and the families, without the component's __init__ (ESPHome)."""
    if "hame_auto_tables" not in sys.modules:
        spec = importlib.util.spec_from_loader("hame_auto_tables", loader=None, is_package=True)
        package = importlib.util.module_from_spec(spec)
        package.__path__ = [str(COMPONENT)]
        sys.modules["hame_auto_tables"] = package
    table = importlib.import_module("hame_auto_tables.table")
    families = [f for n in FILES for f in importlib.import_module(f"hame_auto_tables.families.{n}").FAMILIES]
    return table, families


def common():
    load()
    return sys.modules["hame_auto_tables.families.common"]


def groups(families):
    return sorted({m.optional for f in families for m in f.messages if m.optional})


def compile_with(directory: Path, name: str, families, extras, sources, *flags) -> Path:
    table = load()[0]
    packed = table.pack(families, extras)
    source = directory / "tables.cpp"
    source.write_text('#include "profile.h"\nnamespace esphome::hame_auto {\n' + table.c_source(packed) + "}\n")
    counts = [f"-DHAME_AUTO_{kind.upper()}_COUNT={packed.counts.get(kind, 0)}" for kind in table.KINDS]
    binary = directory / name
    subprocess.run(["g++", "-std=c++17", "-g", "-Wall", "-Wextra", "-Werror", "-D_GLIBCXX_ASSERTIONS",
                    "-fsanitize=address,undefined", f"-I{COMPONENT}", *counts, *flags, "-o", binary, source,
                    COMPONENT / "profile.cpp", *sources], check=True)
    return binary


def build(directory: Path, families=None) -> Path:
    """The command line tool, with every optional group."""
    families = load()[1] if families is None else families
    return compile_with(directory, "tables", families, groups(families), [HERE / "tables_cli.cpp"])


ESPHOME_HEADERS = [
    *(f"components/{c}/{c}.h" for c in ("sensor", "binary_sensor", "text_sensor", "number", "select", "switch",
                                        "text", "button", "hame_at")),
    *(f"core/{h}.h" for h in ("application", "component", "defines", "hal", "log", "preferences", "time")),
]


def build_lifecycle(directory: Path) -> Path:
    """hame_auto.cpp itself, with esphome_stub.h in place of ESPHome."""
    for header in ESPHOME_HEADERS:
        path = directory / "esphome" / header
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('#include "esphome_stub.h"\n')
    return compile_with(directory, "lifecycle", load()[1], [], [HERE / "lifecycle_test.cpp", COMPONENT / "hame_auto.cpp"],
                        f"-I{directory}", f"-I{HERE}", "-Wno-unused-parameter")


class Tables:
    def __init__(self, binary: Path, device_type: str):
        self.p = subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.family = self.ask("type", device_type)["family"]

    def ask(self, *fields):
        self.p.stdin.write("\t".join(fields) + "\n")
        self.p.stdin.flush()
        line = self.p.stdout.readline()
        if not line:
            raise RuntimeError(f"the tables crashed on {fields}")
        return json.loads(line)

    def feed(self, payload):
        """The entities of a status message, {"sensor/Name": value}."""
        return self.ask("feed", payload)

    def set(self, kind, name, value=""):
        """The command a control sends, or None if it refuses."""
        answer = self.ask("set", kind, name, str(value))
        assert "error" not in answer, (kind, name, answer)
        return answer.get("sent")

    def polls(self):
        return self.ask("poll")

    def close(self):
        self.p.stdin.close()
        assert self.p.wait() == 0  # what the sanitizers found at the end
