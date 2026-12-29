"""Device tables: how a family is described, and how it is packed.

`families/*.py` describe each device family with the functions below; `pack()`
turns them into the byte tables `profile.cpp` interprets (the formats are
documented there; the two must agree). No ESPHome imports, so the tests can
use it with plain Python.

A family file defines FAMILIES, a list of Family. Example:

    FAMILY = Family("Venus", types=["HMG", "VNSA"], version="dev_n")
    data = FAMILY.message("data", poll="cd=1", requires=["cel_p", "cel_c"])
    data.sensor("Battery Level", val("cel_c"), **PERCENT)
    data.switch("Backup", val("bac_u", eq("1", "0")), "cd=11,bc={value}")

Entities exist when the device reports (one of) their keys and `when` holds:
  "v>=156" "v<148"      firmware version (Family.version's key)
  "HMG:v>=156"          only checked on that type; others pass
  "set_v=2" "set_v!=2"  value of a key; "?key" reported, "!key" not reported
Several entities with the same name and kind in a row are alternatives: the
first that applies is used.

Commands are templates, see render() in profile.h. A control works out the new
raw value of its key by running its expression backwards, and the template
sees that value for the key too: a schedule needs one template, "bt={tim_0#t0},
et={tim_0#t2},...", for all its controls.
"""

from dataclasses import dataclass, field
import struct

SENSOR, BINARY_SENSOR, TEXT_SENSOR, NUMBER, SELECT, SWITCH, TEXT, BUTTON = range(8)
KINDS = ["sensor", "binary_sensor", "text_sensor", "number", "select", "switch", "text", "button"]
STATE_CLASSES = {None: 0, "measurement": 1, "total_increasing": 2, "total": 3}

# --- expressions --------------------------------------------------------


@dataclass(frozen=True)
class Op:
    code: int
    args: tuple = ()
    kind: str = ""  # how args are packed


def part(i):
    """Part i (from 0) of a value "a|b|c"."""
    return Op(1, (i,), "b")


def bit(offset, width=1):
    return Op(2, (offset, width), "bb")


def mul(factor):
    return Op(3, (factor,), "c")


def rng(lo, hi):
    """Outside: no reading (the devices' sentinels)."""
    return Op(4, (lo, hi), "cc")


NEG = Op(5)
NEG_IF_POSITIVE = Op(6)
INT8 = Op(7)
ROUND = Op(8)


def eq(on, off=""):
    """True when the raw value is `on`; `off` is what a switch sets."""
    return Op(9, (on, off), "ss")


def ne(off, on=""):
    """True unless the raw value is `off`."""
    return Op(10, (off, on), "ss")


@dataclass(frozen=True)
class Mapping:
    entries: tuple  # (code, label, extra)


def codes(entries, default=None):
    """Codes to labels: {"0": "Day", "1": ("Night", extra)}. `extra` is the
    text {x} stands for in a select's command, "!" for an option that is shown
    when the device reports it but cannot be chosen. A label may repeat (two
    codes, one option): choosing it sends the first. `default`: the label of
    codes not listed (without: no value, the entity keeps its state)."""
    rows = []
    for code, label in entries.items():
        label, extra = label if isinstance(label, tuple) else (label, "")
        rows.append((str(code), label, extra))
    return Op(11, (Mapping(tuple(rows)), default or ""), "ms")


TIME = Op(12)  # "8:5" <-> "08:05"


def time_parts(i):
    """Parts i and i + 1 of "a|b|c" are hour and minute <-> "08:05"."""
    return Op(13, (i,), "b")


DAYS = Op(14)  # bit mask <-> the digits of the days, "0123456"
KWH = Op(16)  # "12.34kwh" -> Wh
MAC = Op(17, (0,), "b")  # set: 12 hex digits, upper case
MAC_LOWER = Op(17, (32,), "b")
IPV4 = Op(18)
TIME_PADDED = Op(19)  # as TIME, but set as "08:05"

_AGG = {"sum": 0, "min": 1, "max": 2, "average": 3, "spread": 4, "wrap": 5, "join": 6}


def combine(how, ignore_zero=False, partial=False, items=False):
    """Combine several keys: "sum" (needs all, unless `partial`), "min",
    "max", "average", "spread". Ops before it run on each value, those after
    on the result. "join": the raw values as text, "226.5" (needs the first
    key; no ops before it). "wrap" is for the HMI's energy (inverter.py). `items`: over every part of "a|b|c"."""
    return Op(15, (_AGG[how], ignore_zero | partial << 1 | items << 2), "bb")


@dataclass(frozen=True)
class Expr:
    keys: tuple
    ops: tuple


def val(keys, *ops):
    keys = (keys,) if isinstance(keys, str) else tuple(keys)
    if len(keys) > 1 and not any(o.code == 15 for o in ops):
        raise ValueError(f"{keys}: several keys need combine()")
    if sum(o.code != 15 for o in ops) > 8:
        raise ValueError(f"{keys}: more than 8 ops")
    return Expr(keys, tuple(ops))


# --- families -----------------------------------------------------------


@dataclass
class Entity:
    kind: int
    name: str
    expr: Expr | None = None
    command: str = ""
    command_off: str = ""
    device_class: str = ""
    unit: str = ""
    icon: str = ""
    category: str = ""  # "", "config", "diagnostic"
    disabled: bool = False
    when: tuple = ()
    types: tuple = ()  # only these of the family's types
    always: bool = False  # exists although its keys are not reported
    # sensor
    decimals: int = 0
    state_class: str | None = None
    monotonic: bool = False  # one lower reading is a glitch, two are a reset
    hold: float = 0  # drops up to this much are jitter
    # number
    range: tuple = (0, 0, 1)
    # text
    pattern: str = ""
    max_length: int = 0


@dataclass
class Message:
    family: "Family"
    name: str
    poll: str
    interval: int
    requires: list
    excludes: list
    key_count: int
    when: tuple
    types: tuple
    optional: str  # built only if the configuration asks for this group
    entities: list = field(default_factory=list)

    def _add(self, kind, name, expr=None, **kw):
        for k in ("when", "types"):
            if isinstance(kw.get(k), str):
                kw[k] = (kw[k],)
            kw[k] = tuple(kw.get(k, ()))
        self.entities.append(Entity(kind, name, expr, **kw))

    def sensor(self, name, expr, **kw):
        self._add(SENSOR, name, expr, **kw)

    def binary_sensor(self, name, expr, **kw):
        self._add(BINARY_SENSOR, name, expr, **kw)

    def text_sensor(self, name, expr, **kw):
        self._add(TEXT_SENSOR, name, expr, **kw)

    def number(self, name, expr, command, lo, hi, step=1, **kw):
        self._add(NUMBER, name, expr, command=command, range=(lo, hi, step), **kw)

    def select(self, name, expr, command, **kw):
        """`expr` ends in codes(): its labels are the options."""
        if not any(o.code == 11 for o in expr.ops):
            raise ValueError(f"{name}: a select needs codes()")
        self._add(SELECT, name, expr, command=command, **kw)

    def switch(self, name, expr, command, command_off="", **kw):
        self._add(SWITCH, name, expr, command=command, command_off=command_off, **kw)

    def text(self, name, expr, command, pattern="", max_length=0, **kw):
        """Without a command the text is only kept, for other commands:
        text("Meter MAC", val("$mac", MAC), "", always=True)."""
        self._add(TEXT, name, expr, command=command, pattern=pattern, max_length=max_length or 64, **kw)

    def button(self, name, command, **kw):
        self._add(BUTTON, name, None, command=command, **kw)


class Family:
    def __init__(self, name, types, version="", point_releases=False, aliases=None):
        """`types`: as in the MQTT topic, with ("HME-4") or without ("HMG")
        the suffix; at most 8. `version`: the key of the firmware version;
        `point_releases`: four digits are a point release (1581 = 158.1).
        `aliases`: other names of a type, {"VEPRO": "VNSA"}."""
        if len(types) > 8:
            raise ValueError(f"{name}: at most 8 types")
        self.name, self.types, self.version, self.point_releases = name, list(types), version, point_releases
        self.aliases = aliases or {}
        self.messages: list[Message] = []

    def message(self, name, poll="", requires=(), excludes=(), interval=60, key_count=0, when=(), types=(),
                optional=""):
        """A type of status message, recognised by its keys ("cd=31": with
        that value), asked for with `poll` every `interval` seconds. Put the
        main status first. `when`: only polled if that holds."""
        when = (when,) if isinstance(when, str) else tuple(when)
        types = (types,) if isinstance(types, str) else tuple(types)
        m = Message(self, name, poll, interval, list(requires), list(excludes), key_count, when, types, optional)
        self.messages.append(m)
        return m

    def mask(self, types):
        return sum(1 << self.types.index(t) for t in types) if types else (1 << len(self.types)) - 1


# --- packing ------------------------------------------------------------


@dataclass
class Packed:
    pool: bytes
    code: bytes
    consts: list
    ranges: list
    counts: dict  # kind name -> most entities one device can have


class _Pool:
    def __init__(self):
        self.strings = {}

    def __call__(self, s):
        return self.strings.setdefault(s, None) or s

    def layout(self):
        """Longest first, a string that ends another shares its bytes."""
        out, offsets = bytearray(b"\0"), {"": 0}
        for s in sorted(self.strings, key=lambda s: (-len(s.encode()), s)):
            if s in offsets:
                continue
            raw = s.encode() + b"\0"
            at = out.find(raw)
            if at < 0:
                at = len(out)
                out += raw
            offsets[s] = at
        if len(out) > 0xFFFF:
            raise ValueError("device tables: more than 64 KB of strings")
        return bytes(out), offsets


MAX_ENTITIES = 224  # HameAuto::MAX_ENTITIES
MAX_MESSAGES = 16


def entity_id(kind, name, alternative):
    """entity_id() in hame_auto.cpp: how an entity is remembered."""
    h = 2166136261
    for b in bytes([kind, alternative]) + name.encode():
        h = (h ^ b) * 16777619 & 0xFFFFFFFF
    return h


def check_ids(family, messages):
    """No two entities of a device may be alike, or be remembered alike."""
    if len(messages) > MAX_MESSAGES:
        raise ValueError(f"{family.name}: more than {MAX_MESSAGES} messages")
    for t in family.types:
        seen, names, last, alternative = {}, set(), None, 0
        for m in messages:
            for e in m.entities:
                if not family.mask([t]) & family.mask(e.types or m.types):
                    continue
                alternative = alternative + 1 if last == (e.kind, e.name) else 0
                last = (e.kind, e.name)
                if alternative == 0 and last in names:
                    raise ValueError(f"{family.name}: {KINDS[e.kind]} '{e.name}' twice (put alternatives in a row)")
                names.add(last)
                key = entity_id(e.kind, e.name, alternative)
                if key in seen:
                    raise ValueError(f"{family.name}: rename '{e.name}', its id is that of '{seen[key]}'")
                seen[key] = e.name
        if len(names) > MAX_ENTITIES:
            raise ValueError(f"{family.name}: more than {MAX_ENTITIES} entities")


def select_messages(family, groups):
    return [m for m in family.messages if not m.optional or m.optional in groups]


def pack(families, groups=(), device_class=lambda s: 0, unit=lambda s: 0, icon=lambda s: 0):
    """`groups`: the optional message groups to include. The callbacks give
    ESPHome's indices for those strings."""
    pool = _Pool()
    families = [(f, select_messages(f, groups)) for f in families]
    offsets = None
    # Twice: the first pass collects the strings, the second has their places.
    for final in (False, True):
        if final:
            blob, offsets = pool.layout()

        def s16(s):
            pool(s)
            return struct.pack("<H", offsets[s] if final else 0)

        consts, ranges, shared = [0.0], [], {}
        types = [(t, i, 1 << n) for i, (f, _) in enumerate(families) for n, t in enumerate(f.types)]
        types += [(a, i, f.mask([t])) for i, (f, _) in enumerate(families) for a, t in f.aliases.items()]
        code = bytearray([len(types)]) + bytearray(5 * len(types))

        def place(raw):
            """Put raw in the code once; its offset, 16 bits."""
            if raw not in shared:
                shared[raw] = len(code)
                code.extend(raw)
            if shared[raw] > 0xFFFF:
                raise ValueError("device tables: more than 64 KB")
            return struct.pack("<H", shared[raw])

        def const(v):
            if float(v) not in consts:
                consts.append(float(v))
            return consts.index(float(v))

        def expression(e):
            if e is None:
                return b"\0\0"
            raw = bytes([len(e.keys)]) + b"".join(s16(k) for k in e.keys)
            for op in e.ops:
                raw += bytes([op.code])
                for how, arg in zip(op.kind, op.args):
                    if how == "b":
                        raw += bytes([arg])
                    elif how == "c":
                        raw += bytes([const(arg)])
                    elif how == "s":
                        raw += s16(arg)
                    else:
                        raw += place(bytes([len(arg.entries)]) + b"".join(s16(x) for row in arg.entries for x in row))
            return place(raw + b"\0")

        def conditions(family, when):
            if not when:
                return b"\0\0"
            raw = b""
            for clause in when:
                only, _, rest = clause.partition(":")
                if rest and all(t in family.types for t in only.split("/")):
                    mask, clause = family.mask(only.split("/")), rest
                else:
                    mask = 0xFF
                if clause.startswith("v>="):
                    raw += struct.pack("<BBH", 1, mask, round(float(clause[3:]) * 10))
                elif clause.startswith("v<"):
                    raw += struct.pack("<BBH", 2, mask, round(float(clause[2:]) * 10))
                elif clause[0] in "?!":
                    raw += bytes([5 if clause[0] == "?" else 6, mask]) + s16(clause[1:]) + s16("")
                elif "!=" in clause:
                    k, v = clause.split("!=")
                    raw += bytes([4, mask]) + s16(k) + s16(v)
                elif "=" in clause:
                    k, v = clause.split("=")
                    raw += bytes([3, mask]) + s16(k) + s16(v)
                else:
                    raise ValueError(f"{family.name}: condition '{clause}'")
            return place(raw + b"\0")

        counts = {}
        for i, (family, messages) in enumerate(families):
            head = s16(family.name) + s16(family.version) + bytes([family.point_releases, len(messages)])
            body = b""
            per_type = {t: dict.fromkeys(KINDS, 0) for t in family.types}
            for number, m in enumerate(messages):
                rule = bytes([m.key_count, len(m.requires), len(m.excludes)])
                rule += b"".join(s16(k) for k in [*m.requires, *m.excludes])
                head += s16(m.name) + s16(m.poll) + struct.pack("<H", m.interval) + place(rule)
                # Types a message does not exist on: a condition that is never true.
                never = tuple(f"{t}:v<0" for t in family.types if m.types and t not in m.types)
                head += conditions(family, m.when + never)
                before = {}
                for e in m.entities:
                    mask = family.mask(e.types or m.types)
                    again = before.get("last") == (e.kind, e.name)
                    before["last"] = (e.kind, e.name)
                    for t in family.types:
                        if mask & family.mask([t]):
                            alternatives = before.setdefault(t, set())
                            if not again:
                                alternatives.clear()
                            if (e.kind, e.name) not in alternatives:
                                per_type[t][KINDS[e.kind]] += 1
                                alternatives.add((e.kind, e.name))
                    flags = e.disabled | {"": 0, "config": 1, "diagnostic": 2}[e.category] << 1
                    flags |= e.monotonic << 3 | again << 4 | (e.always or e.kind == BUTTON) << 5
                    rec = bytes([e.kind, number, mask]) + s16(e.name)
                    rec += bytes([device_class(e.device_class), unit(e.unit), icon(e.icon), flags])
                    rec += expression(e.expr) + conditions(family, e.when)
                    if e.kind == SENSOR:
                        rec += bytes([e.decimals, STATE_CLASSES[e.state_class], const(e.hold) if e.hold else 0])
                    elif e.kind == NUMBER:
                        if e.range not in ranges:
                            ranges.append(e.range)
                        rec += s16(e.command) + bytes([ranges.index(e.range)])
                    elif e.kind == SWITCH:
                        rec += s16(e.command) + s16(e.command_off)
                    elif e.kind == TEXT:
                        rec += s16(e.command) + s16(e.pattern) + bytes([e.max_length])
                    elif e.kind in (SELECT, BUTTON):
                        rec += s16(e.command)
                    body += bytes([len(rec) + 1]) + rec
            check_ids(family, messages)
            for found in per_type.values():
                for k, n in found.items():
                    counts[k] = max(counts.get(k, 0), n)
            start = len(code)
            if start > 0xFFFF:
                raise ValueError("device tables: more than 64 KB")
            code += head + body + b"\0"
            for n, (t, index, mask) in enumerate(types):
                if index == i:
                    code[1 + n * 5 : 6 + n * 5] = s16(t.upper()) + struct.pack("<HB", start, mask)
        if len(consts) > 255 or len(ranges) > 255:
            raise ValueError("device tables: too many constants")
    return Packed(blob, bytes(code), consts, ranges or [(0, 0, 1)], counts)


def c_source(p: Packed) -> str:
    """The tables as C++ definitions (without namespace)."""
    def rows(data, text):
        return "\n".join("  " + " ".join(text(x) for x in data[i : i + 24]) for i in range(0, len(data), 24))

    return "\n".join([
        f"static const uint8_t POOL_BYTES[] = {{\n{rows(p.pool, lambda b: f'{b},')}\n}};",
        f"static const uint8_t CODE[] = {{\n{rows(p.code, lambda b: f'{b},')}\n}};",
        f"static const float CONSTS[] = {{{', '.join(repr(float(c)) + 'f' for c in p.consts)}}};",
        "static const float RANGES[][3] = {"
        + ", ".join("{" + ", ".join(repr(float(x)) + "f" for x in r) + "}" for r in p.ranges) + "};",
        "extern const Tables TABLES = {reinterpret_cast<const char *>(POOL_BYTES), CODE, CONSTS, RANGES};",
        "",
    ])
