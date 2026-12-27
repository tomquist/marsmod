"""B2500: v1 (HMB) and v2/v3 (HMA, HMF, HMK, HMJ).

Entity names are those of devices/b2500-v2.yaml, so that Home Assistant keeps
its entities when a B2500 moves to this firmware.
"""

from ..table import Family, ROUND, TIME, bit, codes, combine, eq, mul, rng, val
from .common import (CELL, CT_TYPES, CURRENT, ENERGY, PERCENT, POWER, SIGNAL, TEMPERATURE, TIME_PATTERN, VOLTAGE,
                     meter_mac)

RUNTIME = ["pe", "kn", "do", "p1", "p2", "w1", "w2", "vv", "o1", "o2", "g1", "g2"]
CT = rng(-59999, 59999)  # from 60000 (e.g. 65535): no reading
HEX = "0123456789abcdef"


def soc(key):
    return val(key, rng(0, 100))


def status(d):
    """What v1 and v2 report alike."""
    d.sensor("Battery Percentage", soc("pe"), **PERCENT)
    d.sensor("Battery Capacity", val("kn"), unit="Wh", device_class="energy_storage", state_class="measurement")
    for n in "12":
        d.sensor(f"Input {n} Power", val("w" + n), **POWER)
        d.sensor(f"Output {n} Power", val("g" + n), **POWER)
    d.sensor("Total Input Power", val(["w1", "w2"], combine("sum")), **POWER)
    d.sensor("Total Output Power", val(["g1", "g2"], combine("sum")), **POWER)
    d.sensor("Temperature Min", val("tl"), **TEMPERATURE)
    d.sensor("Temperature Max", val("th"), **TEMPERATURE)
    d.sensor("WiFi Signal Strength", val("ws", rng(-120, -1)), **SIGNAL)
    d.sensor("Host Battery SoC", soc("a0"), **PERCENT)
    d.sensor("Extra 1 Battery SoC", soc("a1"), **PERCENT, disabled=True)
    d.sensor("Extra 2 Battery SoC", soc("a2"), **PERCENT, disabled=True)
    d.sensor("Firmware Version", val("vv"), category="diagnostic")
    d.sensor("Firmware Subversion", val("sv"), category="diagnostic", disabled=True)
    d.text_sensor("Device Firmware (FC)", val("fc"), category="diagnostic", disabled=True)
    d.text_sensor("Scene", val("cj", codes({"0": "Day", "1": "Night", "2": "Dusk/Dawn"})))

    power = {"device_class": "power"}
    problem = {"device_class": "problem"}
    for n in "12":
        d.binary_sensor(f"Input {n} Charging", val("p" + n, bit(0)), **power)
        # The HMJ does not report it.
        types = {} if d.family.types == ["HMB"] else {"types": ("HMA", "HMF", "HMK")}
        d.binary_sensor(f"Input {n} Pass Through", val("p" + n, bit(1)), **power, **types)
        d.binary_sensor(f"Output {n} Active", val("o" + n, bit(0)), **power)
    d.binary_sensor("Temperature Charging Alarm", val("tc", bit(0)), **problem)
    d.binary_sensor("Temperature Discharge Alarm", val("tf", bit(0)), **problem)
    d.binary_sensor("Battery Pack 1 Connected", val("b1", bit(0)))
    d.binary_sensor("Battery Pack 2 Connected", val("b2", bit(0)))
    # Pack status, firmware >= 212.17: l0 = host, l1 bits 0-3 extra 2, 4-7 extra 1.
    for pack, key, base, hidden in [("Host", "l0", 0, False), ("Extra 1", "l1", 4, True), ("Extra 2", "l1", 0, True)]:
        for i, (flag, device_class) in enumerate([("Discharging", "power"), ("Charging", "battery_charging"),
                                                  ("Depth of Discharge", "problem"), ("Undervoltage", "problem")]):
            d.binary_sensor(f"{pack} Battery {flag}", val(key, bit(base + i)), device_class=device_class,
                            disabled=hidden)

    d.button("Refresh", d.poll, icon="mdi:refresh", disabled=True)
    d.button("Restart", "cd=10", icon="mdi:restart", disabled=True)
    d.button("Factory Reset", "cd=11", icon="mdi:delete-forever", disabled=True)


def cells(family):
    m = family.message("cells", poll="cd=13", requires=["a" + h for h in HEX[:14]], optional="cells")
    for pack, prefix, hidden in [("host", "a", False), ("extra1", "b", True), ("extra2", "c", True)]:
        for i, h in enumerate(HEX):
            m.sensor(f"Cell Voltage {pack} {i + 1:02d}", val(prefix + h, rng(1, 100000), mul(0.001)), **CELL,
                     disabled=hidden)
        for how, label in [("min", "Min Cell Voltage"), ("max", "Max Cell Voltage"),
                           ("spread", "Cell Voltage Difference"), ("average", "Average Cell Voltage")]:
            m.sensor(f"{label} {pack}", val([prefix + h for h in HEX], combine(how, ignore_zero=True), mul(0.001)),
                     **CELL, disabled=hidden)


def calibration(family):
    m = family.message("calibration", poll="cd=21", requires=["cf", "df"], key_count=2, optional="calibration")
    for name, key in [("Calibration Charge", "cf"), ("Calibration Discharge", "df")]:
        m.sensor(name, val(key, mul(1 / 3600), ROUND), unit="mAh", category="diagnostic")


V1 = Family("B2500 v1", types=["HMB"], version="vv")
v1 = V1.message("data", poll="cd=1", requires=RUNTIME)
status(v1)
# Commands: the codes that do not write the battery's flash (17 for 3, ...), as
# in hm2mqtt. The threshold and the outputs have none.
# Firmware up to 140 ignores them. The new ones come first: an entity that was
# learned before there were two keeps the first.
V1_NEW = {"when": "v>=141"}
for mode, limit in [(17, V1_NEW), (3, {})]:
    v1.select("Charging Mode", val("cs", codes({"0": "PV2 Pass Through", "1": "Fully Charge Then Discharge"})),
              f"cd={mode},md={{value}}", **limit)
for depth, limit in [(19, V1_NEW), (5, {})]:
    v1.number("Discharge Depth", val("do"), f"cd={depth},md={{value}}", 0, 100, unit="%",
              icon="mdi:battery-arrow-down", **limit)
v1.number("Battery Output Threshold", val("lv"), "cd=6,md={value}", 0, 800, unit="W", device_class="power")
for n in (1, 2):  # v1 has no such code for the outputs
    v1.switch(f"Output {n} Enabled", val("cd", bit(0, 2), bit(n - 1)), "cd=4,md={value}", icon="mdi:power-socket")
cells(V1)
calibration(V1)

V2 = Family("B2500 v2/v3", types=["HMA", "HMF", "HMK", "HMJ"], version="vv")
# HMJ firmware up to 108 only answers with the zero.
v2 = V2.message("data", poll="cd=01", requires=RUNTIME)
status(v2)
# lv is not a setting on v2: it is the current output setpoint (out1 + out2).
v2.sensor("Battery Output Threshold", val("lv"), unit="W", device_class="power")
for name, key in [("Daily Battery Charging", "bc"), ("Daily Battery Discharging", "bs"), ("Daily PV Charging", "pt"),
                  ("Daily Micro Reverse Output Power", "it")]:
    v2.sensor(name, val(key), **ENERGY)
v2.sensor("CT Automatic Power Size", val("sp"), **POWER)
v2.sensor("CT Transmitted Power", val("st", CT), **POWER)
for n in range(3):
    v2.sensor(f"CT Clip Power {n + 1}", val(f"m{n}", CT), **POWER)
# Despite the app's name, this is the B2500's own output (g1 + g2).
v2.sensor("Micro Inverter Power", val("m3", CT), **POWER)
v2.sensor("Rated Output Power", val("lmo"), **POWER)
v2.sensor("Rated Input Power", val("lmi"), **POWER)
v2.binary_sensor("CT Connected", val("sg", bit(0)), device_class="power")
v2.binary_sensor("Rated Power Limited", val("lmf", bit(0)))
v2.text_sensor("CT Status", val("c1", codes({
    "5": "Preparing to diagnose CT001 (Step 1)", "6": "Preparing to diagnose CT001 (Step 2)",
    "7": "Diagnosing CT001 equipment", "8": "Diagnosing CT001 channel", "9": "Diagnosis timeout",
    "10": "Charging in progress", "11": "Unable to find channel", "12": "Full battery: PV pass-through",
}, default="Not in diagnosis")))
v2.text_sensor("CT Type", val("ct_t", codes(CT_TYPES, default="None")), disabled=True)

# Older firmware ignores the codes that do not write the flash (200.5 takes both).
NEW = {"when": ["HMJ:v>=110", "HMA/HMF/HMK:v>=215"]}
for depth, limit in [(19, NEW), (5, {})]:
    v2.number("Discharge Depth", val("do"), f"cd={depth},md={{value}}", 0, 100, unit="%",
              icon="mdi:battery-arrow-down", **limit)
for mode, limit in [(17, NEW), (3, {})]:
    v2.select("Charging Mode", val("cs", codes({
        "0": "Simultaneous Charging/Discharging", "1": "Fully Charge Then Discharge"})), f"cd={mode},md={{value}}",
              **limit)
for adaptive, limit in [(18, NEW), (4, {})]:
    v2.switch("Adaptive Mode", val("md", bit(0)), f"cd={adaptive},md={{value}}", icon="mdi:auto-fix", **limit)
# HMJ firmware up to 110 cannot be set to Phase 1 (it starts a detection).
PHASES = {"1": "Phase 2", "2": "Phase 3", "3": "All Phases", "255": "Auto-detect"}
v2.select("CT Connected Phase", val("c0", codes({"0": ("Phase 1", "!"), **PHASES})), "cd=22,md={value}", types="HMJ",
          when="v<111")
v2.select("CT Connected Phase", val("c0", codes({"0": "Phase 1", **PHASES})), "cd=22,md={value}")
# tc_dis=0 means feed-in on.
v2.switch("Surplus Feed-in", val("tc_dis", eq("0", "1")), "cd=31,touchuan_disa={value}", icon="mdi:transfer",
          when=["HMJ:v>=108", "HMA/HMF/HMK:v>=226"])
# How a full battery passes PV through while surplus feed-in is on: 1 through
# the converters, measured; 0 with the converters off. HMJ >= 116.
v2.switch("Full Battery Pass-Through", val("fktc", eq("1", "0")), "cd=38,fktc={value}", icon="mdi:battery-arrow-up")

# The external meter. The battery reports it only as CT Type, so these are
# kept here until a restart. Set the MAC first. HMJ firmware up to 116 takes a
# meter it has no driver for (8 and up), and is then without one.
meter_mac(v2, "cd=27,meter={meter},mac={mac}", disabled=True)
NO_MAC = "000000000000"
METERS = {str(i): (label, ",mac=" + {"CT001": "{$mac|" + NO_MAC + "}", "Shelly Pro 3EM": NO_MAC}.get(label, "{$mac}"))
          for i, label in enumerate(["CT001", "Shelly Pro 3EM", "P1 Meter", "CT002", "CT003", "Shelly EM Gen3",
                                     "Shelly Pro EM50", "EcoTracker", "SMR-P1", "SMR-IR", "SMR-TIC", "TPM2-100CT"])}
for meters, limit in [(dict(list(METERS.items())[:8]), {"types": "HMJ", "when": "v<117"}), (METERS, {})]:
    v2.select("Meter Type", val("$meter", codes(meters)), "cd=27,meter={value}{x}", icon="mdi:meter-electric",
              always=True, disabled=True, **limit)

# The clock is in UTC; the schedule uses the offset in minutes, a multiple of
# 10, set only with cd=9 (by the app, too).
v2.button("Sync Time", "cd=8,wy={@z},yy={@y},mm={@n},rr={@r},hh={@s},mn={@t},ss={@S}", icon="mdi:clock-sync",
          disabled=True)
v2.number("Time Zone Offset", val("$wy"), "cd=9,wy={value}", -720, 720, step=10, unit="min", icon="mdi:map-clock",
          category="config", always=True, disabled=True)

# Schedule: reported as dN (enabled), eN (start), fN (end), hN (output W); set
# with cd=20 listing every period as aN/bN/eN/vN. md=0 applies it and turns
# adaptive mode off. Periods the device does not report are left out.
PERIOD = "a{0}={{d{0}}},b{0}={{e{0}}},e{0}={{f{0}}},v{0}={{h{0}}}"
SCHEDULE = ",md=0" + "".join("[," + PERIOD.format(n) + "]" for n in range(1, 6))
SCHEDULES = [("cd=20" + SCHEDULE, NEW), ("cd=7" + SCHEDULE, {})]
for n in range(1, 6):
    for command, limit in SCHEDULES:
        v2.switch(f"Time Period {n} Enabled", val(f"d{n}", bit(0)), command, icon="mdi:clock-time-four-outline",
                  **limit)
    for command, limit in SCHEDULES:
        v2.text(f"Time Period {n} Start Time", val(f"e{n}", TIME), command, pattern=TIME_PATTERN, max_length=5,
                **limit)
    for command, limit in SCHEDULES:
        v2.text(f"Time Period {n} End Time", val(f"f{n}", TIME), command, pattern=TIME_PATTERN, max_length=5, **limit)
    for command, limit in SCHEDULES:
        v2.number(f"Time Period {n} Output Value", val(f"h{n}"), command, 0, 800, unit="W", **limit)

# Firmware HMJ >= 102, others >= 224.3; older ones ignore the request.
diagnosis = V2.message("ct_diagnosis", poll="cd=28", interval=300, requires=["dchrg_t", "seq_s"], excludes=["pe"],
                       when=["HMJ:v>=102", "HMA/HMF/HMK:v>=224"])
diagnosis.text_sensor("Phase Detection", val("seq_s", codes({
    "0": "Idle", "1": "Detecting", "2": "Failed", "3": "Done"})), icon="mdi:sine-wave", disabled=True)
# HMJ firmware 110 and 116 ignore both.
diagnosis.select("Recharge Mode", val("dchrg_t", codes({"0": "Single Phase", "1": "Three Phase"})),
                 "cd=27,dchrg={value}", icon="mdi:flash", disabled=True, when="HMJ:v>=117")
diagnosis.button("Phase Diagnosis", "cd=27,seq_check", icon="mdi:sine-wave", disabled=True, when="HMJ:v>=117")

electrical = V2.message("electrical", poll="cd=16", requires=["bb", "bv", "bc", "sb", "sv", "sc", "lb", "lv", "lc"],
                        optional="electrical")
for name, voltage, current, hidden in [
    ("Input {} 1", "m1", "c1", False), ("Input {} 2", "m2", "c2", False), ("Output {} 1", "i1", "c3", False),
    ("Output {} 2", "i2", "c4", False), ("Host Battery {}", "bv", "bc", False),
    ("Extra Battery 1 {}", "sv", "sc", True), ("Extra Battery 2 {}", "lv", "lc", True),
]:
    electrical.sensor(name.format("Voltage"), val(voltage, mul(0.001)), **VOLTAGE, disabled=hidden)
    electrical.sensor(name.format("Current"), val(current, mul(0.001)), **CURRENT, disabled=hidden)
cells(V2)
calibration(V2)

FAMILIES = [V1, V2]
