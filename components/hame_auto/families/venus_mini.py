"""Venus E Mini (VNSEMINI).

Second-generation Venus firmware: its keys and command numbers have nothing in
common with those of the Venus C/D/E. It matches the command as text, so
"cd=01", not "cd=1"; the values are read in order, so none may be left out.
"""

from ..table import DAYS, Family, IPV4, MAC as UPPER, NEG_IF_POSITIVE, TIME_PADDED, codes, eq, mul, val
from .common import (DAYS_PATTERN, ENERGY, PERCENT, POWER, SIGNAL, TEMPERATURE, TIME_PATTERN, meter_mac,
                     network)

MINI = Family("Venus E Mini", types=["VNSEMINI"], version="pmu")
d = MINI.message("data", poll="cd=01", requires=["gp", "lp", "soc", "be", "pmu", "wif_s", "mq_s", "m1", "time"])

CLOCK = "mdi:clock-time-four-outline"
UNKNOWN = ("Unknown", "!")  # as the option for codes not listed

# gp: negative = importing. ig and inv_p have always been equal to it.
# dpt: negative = discharging.
for name, key, hidden in [
    ("Grid Power", "gp", False), ("Grid Power (Alt)", "ig", True), ("Backup Power", "lp", False),
    ("Inverter Power", "inv_p", True), ("Battery Power", "dpt", False),
]:
    d.sensor(name, val(key), **POWER, disabled=hidden)
d.sensor("Battery State of Charge", val("soc", mul(0.1)), **PERCENT, decimals=1)
d.sensor("Battery Energy Stored", val("be"), unit="Wh", device_class="energy_storage", state_class="measurement")
for name, key in [("Battery Discharged", "bd"), ("Battery Charged", "bc"), ("Grid Imported", "gs"),
                  ("Load Consumed", "gb"), ("Grid Exported", "gp")]:
    d.sensor(f"{name} Energy Today", val("d" + key), **ENERGY)
    d.sensor(f"{name} Energy Total", val("t" + key), **ENERGY)
for n in "12":  # not in older firmware (295)
    d.sensor(f"Cell {n} Temperature", val(f"cell{n}_t", mul(0.1)), **TEMPERATURE, decimals=1)
d.sensor("WiFi Signal", val("wifi_a", NEG_IF_POSITIVE), **SIGNAL, icon="mdi:wifi")
for name, key, hidden in [("PMU", "pmu", False), ("Inverter", "inv", True), ("DCDC", "dcdc", True)]:
    d.sensor(f"{name} Firmware Version", val(key), icon="mdi:information", category="diagnostic", disabled=hidden)
# The meter code last set; 0 until then, which is also the CT001's.
d.sensor("CT Type", val("ct_type"), icon="mdi:current-ac")
d.sensor("CT Phase", val("ct_ph"), icon="mdi:sine-wave")  # found by phase detection; 0: none yet
d.binary_sensor("Meter Connected", val("ct", eq("1")), device_class="connectivity", icon="mdi:meter-electric")
d.text_sensor("Device State", val("dev_sta", codes({
    "0": "Standby", "1": "Charging", "2": "Discharging", "3": "Bypass", "4": "Discharging", "5": "Fault",
}, default="Unknown")), icon="mdi:state-machine")
d.text_sensor("Device Time", val("time"), icon=CLOCK)  # local, "2026-8-23 7:47:40"
d.sensor("Bluetooth Lock (Raw)", val("bbs"), icon="mdi:bluetooth", disabled=True)
for name, key in [("Load State", "ls"), ("Grid Mode", "gs"), ("Server State", "ser")]:
    d.sensor(name, val(key), icon="mdi:help-circle-outline", disabled=True)

d.number("Depth of Discharge", val("do"), "cd=44,do={value}", 30, 90, unit="%", device_class="battery")
# Every other code behaves like 0. AI follows a plan from Marstek's cloud.
d.select("Working Mode", val("cm", codes({
    "0": "Automatic", "1": "UPS", "2": "Manual", "3": "AI"}, default="Automatic")), "cd=02,md={value}", icon="mdi:cog")
d.number("UPS Charge Power", val("ups_p"), "cd=64,ups_p={value}", 100, 1500, unit="W", device_class="power",
         icon="mdi:battery-charging")
# Own phase, or the sum of all three.
d.select("Phase Mode", val("rechg_type", codes({"0": "Own Phase", "1": "All Phases"}, default="Own Phase")),
         "cd=63,ct_chg_type={value}", icon="mdi:sine-wave")
# Older firmware does not report ogpc: 0, its default.
LIMITS = "cd=57,gps={gps?0=0;1=1},ogpc={ogpc?1=1|0}"
for name, key, options, icon in [
    ("Feed-in", "gps", ("800 W", "1500 W"), "mdi:transmission-tower-export"),
    ("Grid Charge", "ogpc", ("1250 W", "800 W"), "mdi:transmission-tower-import"),
]:
    d.select(f"{name} Power Limit", val(key, codes({"0": options[0], "1": options[1], "": UNKNOWN}, default="Unknown")),
             LIMITS, icon=icon)
d.switch("Status LED", val("leds", eq("0", "1")), "cd=56,led={value}", icon="mdi:led-on")
# 1, 3: advertising stops after ten minutes; 2, 4: on; 0: never set, on. The
# "labels" are the switch's state, the first two rows what off and on send.
d.switch("Bluetooth Advertising", val("bbs", codes({"1": "0", "2": "1", "0": "1", "3": "0", "4": "1"})),
         "cd=55,adv={value}", icon="mdi:bluetooth")
LOCAL_API = {"command": "cd=65,en={lapi_en},sp={self_port},rp={rem_port}",
             "when": ("?lapi_en", "?self_port", "?rem_port")}
d.switch("Local API Enabled", val("lapi_en", eq("1", "0")), icon="mdi:lan", **LOCAL_API)
d.number("Local API Port", val("self_port"), lo=1, hi=65535, icon="mdi:numeric", **LOCAL_API)

# Schedule, used in the mode Manual. Each command sets a whole slot.
for n in range(1, 7):
    slot = f"cd={46 + n},m={{m{n}}},mp={{mp{n}}},ms={{ms{n}?0=0;1=1;2=2;3=3}},st={{st{n}}},et={{et{n}}},re={{re{n}}}"
    name = f"Schedule Slot {n} "
    d.switch(name + "Enabled", val(f"m{n}", eq("1", "0")), slot, icon=CLOCK)
    d.number(name + "Power", val(f"mp{n}"), slot, 0, 1500, unit="W", device_class="power", icon="mdi:flash")
    for which, key in [("Start", "st"), ("End", "et")]:
        d.text(f"{name}{which} Time", val(f"{key}{n}", TIME_PADDED), slot, pattern=TIME_PATTERN, max_length=5,
               icon=CLOCK)
    d.select(name + "Direction", val(f"ms{n}", codes({
        "0": "Idle", "1": "Charge", "2": "Discharge", "3": "Self Consumption", "": UNKNOWN}, default="Unknown")),
        slot, icon="mdi:swap-vertical")
    d.text(name + "Weekday", val(f"re{n}", DAYS), slot, pattern=DAYS_PATTERN, max_length=7, icon="mdi:calendar-week")

# Not reported back (ct_type is 0 for both no meter and a CT001). The meters
# found without a MAC get zeros.
MAC, OPTIONAL_MAC, NO_MAC = "{$mac}", "{$mac|000000000000}", "000000000000"
d.select("Meter Type", val("$meter", codes({
    "0": ("CT001", OPTIONAL_MAC), "1": ("Shelly Pro 3EM", NO_MAC), "2": ("P1 Meter", OPTIONAL_MAC),
    "3": ("CT002", MAC), "4": ("CT003", MAC), "5": ("Shelly EM Gen3", MAC), "6": ("Shelly Pro EM50", MAC),
    "7": ("EcoTracker", OPTIONAL_MAC), "8": ("SMR-P1", MAC), "9": ("SMR-IR", MAC), "10": ("SMR-TIC", MAC),
    "11": ("TPM2-100CT", MAC),
})), "cd=18,ct_t={value},mac={x}", always=True, icon="mdi:meter-electric", disabled=True)
meter_mac(d, "cd=18,ct_t={meter},mac={mac}", UPPER, disabled=True)
# Where the P1 Meter and the EcoTracker are polled.
d.text("Meter IP", val("$meter_ip", IPV4), "cd=66,meter_ip={value}", pattern="([0-9]{1,3}[.]){3}[0-9]{1,3}",
       max_length=15, always=True, icon="mdi:ip-network", disabled=True)

for name, command, icon in [
    ("Restart", "cd=61,rst=1", "mdi:restart"), ("Refresh", "cd=01", "mdi:refresh"),
    ("Get CT Power", "cd=19", "mdi:current-ac"),
    ("Sync Time", "cd=33,d={@d},m={@m},y={@Y},h={@H},mi={@M},s={@S}", "mdi:clock-sync"),
    ("Factory Reset", "cd=05", "mdi:delete-forever"), ("Phase Detection", "cd=58,dt=1", "mdi:sine-wave"),
]:
    d.button(name, command, icon=icon, disabled=True)

# The meter's phases; zero without one.
ct = MINI.message("ct", poll="cd=19", requires=["power_a", "power_b", "power_c"])
for name, key in [("Phase A Power", "a"), ("Phase B Power", "b"), ("Phase C Power", "c"), ("Total CT Power", "s")]:
    ct.sensor(name, val("power_" + key), **POWER)

network(MINI.message("network", poll="cd=03", interval=300, requires=["ip", "gate", "mask"]))

FAMILIES = [MINI]
