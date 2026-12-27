"""Venus C/E (HMG), Venus E 3.0 (VNSE3), Venus A (VNSA) and Venus D (VNSD).

Venus A firmware 150.8 calls itself VEPRO.

dev_n is the control firmware; point releases have four digits (1492 = 149.2).
"""

from ..table import DAYS, Family, NEG, ROUND, codes, combine, eq, mul, part, rng, time_parts, val
from .common import (
    CT_TYPES, CURRENT, DAYS_PATTERN, ENERGY, PERCENT, POWER, SIGNAL, TEMPERATURE, TIME_PATTERN, VOLTAGE,
    meter_mac, network,
)

VNS = ("VNSE3", "VNSA", "VNSD")
PV = ("VNSA", "VNSD")
KWH = {**ENERGY, "unit": "kWh", "decimals": 2}
EUR = {"unit": "€", "device_class": "monetary", "decimals": 3}
WATTS = {"unit": "W", "icon": "mdi:flash"}
OFF = {"disabled": True}
VERSION = {"icon": "mdi:information"}
MILLIVOLT = {**VOLTAGE, "unit": "mV", "decimals": 0}
TENTHS = {**TEMPERATURE, "decimals": 1}

VENUS = Family("Venus", types=["HMG", *VNS], version="dev_n", point_releases=True, aliases={"VEPRO": "VNSA"})
d = VENUS.message("data", poll="cd=1", requires=["cel_p", "cel_c", "dev_n", "wor_m"])

d.sensor("Battery Capacity", val("cel_p", mul(10)), unit="Wh", device_class="energy_storage",
         state_class="measurement")
d.sensor("Battery State of Charge", val("cel_c"), **PERCENT)
# pvN = 0.1 W|connected. pv = today|this month, 10 Wh.
PV_KEYS = [f"pv{n}" for n in range(1, 5)]
for key in PV_KEYS:
    d.sensor(f"{key.upper()} Power", val(key, part(0), mul(0.1)), **POWER, decimals=1)
    d.binary_sensor(f"{key.upper()} Connected", val(key, part(1), eq("1")), device_class="connectivity",
                    icon="mdi:solar-power", **OFF)
d.sensor("Total PV Power", val(PV_KEYS, part(0), combine("sum", partial=True), mul(0.1)), **POWER, decimals=1)
d.sensor("PV Energy Today", val("pv", part(0), mul(10)), **{**ENERGY, "monotonic": False})
d.sensor("PV Energy This Month", val("pv", part(1), mul(10)), **ENERGY)
for name, key in [("Total Charging", "tot_i"), ("Total Discharge", "tot_o"), ("Daily Charging", "ele_d"),
                  ("Monthly Charging", "ele_m"), ("Daily Discharge", "grd_d"), ("Monthly Discharge", "grd_m")]:
    d.sensor(f"{name} Capacity", val(key, mul(0.01)), **KWH)
# 0.001 EUR; later firmware uses the keys for something else.
for name, key, below, state_class in [
    ("Daily Income", "inc_d", 153, "total"), ("Monthly Income", "inc_m", 153, "total"),
    ("Total Income", "inc_a", 153, None), ("Charging Price", "prc_c", 147, None),
    ("Discharge Price", "prc_d", 147, None),
]:
    d.sensor(name, val(key, mul(0.001)), **EUR, state_class=state_class, types="HMG", when=f"v<{below}")
d.sensor("Off Grid Power", val("grd_f"), unit="VA", device_class="apparent_power", state_class="measurement")
d.sensor("Combined Power", val("grd_o"), **POWER)
d.sensor("Battery Power", val("bp"), **POWER)
d.sensor("Battery Power (Calculated)", val("rp"), **POWER, **OFF)
d.sensor("Grid Power", val("gp"), **POWER)
# Tenths on the Venus E 3.0. Not device class battery: that is the charge.
for types, scale in [("VNSE3", [mul(0.1)]), (("HMG", *PV), [])]:
    d.sensor("Battery Health", val("soh", *scale), unit="%", icon="mdi:battery-heart-variant",
             state_class="measurement", decimals=len(scale), types=types)
d.sensor("WiFi Signal Strength", val("wif_s", NEG), **SIGNAL)
d.sensor("Device Version", val("dev_n"), **VERSION)
for name, key in [("BMS", "bms_v"), ("Inverter", "inv_v"), ("MPPT", "mppt")]:
    d.sensor(f"{name} Version", val(key), **VERSION, **OFF)
d.sensor("Shelly Port", val("shelly_p"), icon="mdi:lan", **OFF)
d.sensor("HTTP Server Type", val("htt_p"), **OFF)
d.sensor("Phase Diagnosis Status", val("seq_s"), icon="mdi:sine-wave", **OFF)
# 0: OK. A price on HMG 146, unused on 147.
d.sensor("Meter Error", val("prc_c"), icon="mdi:meter-electric-outline", when="HMG:v>=148", **OFF)

d.text_sensor("Communication Module Version", val("fc_v"), **VERSION, **OFF)
d.text_sensor("WiFi Name", val("wifi_n"), icon="mdi:wifi")
# Hex digits; the HMG always reports 0.
d.text_sensor("Error Code", val("err_t"), icon="mdi:alert-circle", types=VNS)
d.text_sensor("Warning Code", val("err_a"), icon="mdi:alert", types=VNS)
d.text_sensor("MPPT Error Code", val("em"), icon="mdi:solar-power-variant-outline", **OFF)
d.text_sensor("Working Status", val("grd_t", codes({
    "0": "Sleep Mode", "2": "Charging", "3": "Discharging", "4": "Backup Mode", "5": "OTA Upgrade",
    "6": "Bypass Status"}, default="Standby")), icon="mdi:state-machine")
d.text_sensor("Battery Working Status", val("cel_s", codes({
    "1": "Not Working", "2": "Charging", "3": "Discharging"}, default="Unknown")), icon="mdi:battery")
d.text_sensor("CT Status", val("gct_s", codes({"1": "Connected", "2": "Weak Signal"}, default="Not Connected")),
              icon="mdi:connection")
d.text_sensor("Phase Type", val("phase_t", codes({
    "1": "Phase A", "2": "Phase B", "3": "Phase C", "4": "Not Detected"}, default="Unknown")), icon="mdi:sine-wave")
d.text_sensor("Bluetooth State", val("ble", codes({
    "0": "Not Initialised", "1": "Advertising", "2": "Connected", "3": "Disconnected", "4": "Not Advertising"})),
              icon="mdi:bluetooth-settings", **OFF)

# --- meter ---
# Codes as in cd=18,meter=; with what is sent as MAC. The meters found by IP
# address take one if there is one, a Shelly Pro 3EM always zeros.
NO_MAC, MAC, ANY_MAC = "000000000000", ",mac={$mac}", "[,mac={$mac}]"
METERS = {str(i): meter for i, meter in enumerate([
    ("CT001", ",mac={$mac|" + NO_MAC + "}"), ("Shelly Pro 3EM", ",mac=" + NO_MAC), ("P1 Meter", ANY_MAC),
    ("CT002", MAC), ("CT003", MAC), ("Shelly EM Gen3", MAC), ("Shelly Pro EM50", MAC), ("EcoTracker", ANY_MAC),
    ("SMR-P1", MAC), ("SMR-IR", MAC), ("SMR-TIC", MAC), ("TPM2-100CT", MAC), ("Stromleser", ANY_MAC)])}
# ct_t: the HMG reports codes of its own, the others those of cd=18.
d.text_sensor("CT Type", val("ct_t", codes({"0": "No Meter Detected", **CT_TYPES, "14": "Stromleser",
                                            "15": "IOmeter"})), icon="mdi:current-ac", types="HMG")
d.text_sensor("CT Type", val("ct_t", codes({**{k: label for k, (label, _) in METERS.items()}, "13": "IOmeter"})),
              icon="mdi:current-ac", types=VNS)
# The highest code depends on the firmware. prc_d reports the meter (with
# c_ratio), but not on an HMG before 149: there it is only kept here.
for highest, types, when in [(11, "HMG", "v>=156"), (7, "HMG", "v>=149"), (7, "HMG", "v>=148"), (6, "HMG", "v>=147"),
                             (4, "HMG", "v<147"), (11, "VNSE3", "v<144.1"), (12, VNS, ())]:
    known = when not in ("v>=148", "v>=147", "v<147")
    d.select("Meter Type", val("prc_d" if known else "$meter", codes(dict(list(METERS.items())[: highest + 1]))),
             "cd=18,meter={value}{x}", icon="mdi:meter-electric", types=types,
             when=[*([when] if when else []), *(["?c_ratio"] if known else [])], always=not known, **OFF)
for key, types, when in [("prc_d", "HMG", ["v>=149", "?c_ratio"]), ("prc_d", VNS, ["?c_ratio"]), ("$meter", "HMG", []),
                         ("$meter", VNS, [])]:
    meter_mac(d, "cd=18,meter={meter},mac={mac}", key=key, types=types, when=when, **OFF)
d.select("Recharge Mode", val("dchrg_t", codes({"0": "Single Phase", "1": "Three Phase"}, default="Single Phase")),
         "cd=18,dchrg={value}", icon="mdi:flash")

# --- modes ---
# Passive (Local API) and Modbus are entered there, not with cd=2. The app
# sends nl=1 with AI. Trading: HMG up to 146.
MODES = {"0": "Automatic", "1": "Manual", "5": ("AI", ",nl=1"), "3": ("Passive (Local API)", "!")}
for modes, types, when in [({"2": "Trading"}, "HMG", "v<146.1"), ({}, "HMG", ()), ({"10": ("Modbus", "!")}, VNS, ())]:
    d.select("Working Mode", val("wor_m", codes({**MODES, **modes})), "cd=2,md={value}{x}", icon="mdi:cog",
             types=types, when=when)
# Turning it on also sets the mode: Automatic while the meter delivers data.
d.switch("Auto Switch Working Mode", val("cts_m", eq("1", "0")), "cd=8,dt={value}", icon="mdi:auto-fix")
# 255: not supported.
d.select("Parallel Mode", val("par", codes({
    "0": "Turned Off", "1": "Wiring Check", "2": "Turned On", "255": ("Unknown", "!")}, default="Unknown")),
         "cd=23,pm={value}", icon="mdi:call-split", **OFF)

# --- power ---
# set_v is a code, cd=15 takes watts. Each model and firmware accepts only
# some; one it reports but does not accept is shown. HMG 147 has no cd=15.


def power_versions(watts, refused=()):
    """{code: watts} as a map; `refused` are those that are only shown."""
    return val("set_v", codes({c: (f"{w}W Version", "!" if c in refused else str(w)) for c, w in watts.items()}))


V600, V800, V2500, V1200, V2200 = {"2": 600}, {"1": 800}, {"0": 2500}, {"4": 1200}, {"3": 2200}
VNSA_WATTS = {**V800, **V1200, "5": 1500, "0": 1500}
NOT_147 = "HMG:dev_n!=147"
for watts, refused, types, when in [
    # On 600 W these ignore every change.
    (V600, "2", (), ["set_v=2", "HMG:v>=149", "VNSE3/VNSA/VNSD:v<149"]),
    ({**V600, **V800, **V2500}, "2", "HMG", ["set_v=2", NOT_147]),
    ({**V600, **V800, **V2500}, "", "VNSE3", "v>=149"),
    ({**V800, **V2500}, "", ("HMG", "VNSE3"), NOT_147),
    ({**V600, **VNSA_WATTS}, "2", "VNSA", "set_v=2"),
    (VNSA_WATTS, "", "VNSA", ()),
    ({**V800, **V1200, **V2200, **V2500}, "0", "VNSD", ["set_v=0", "v<149"]),
    ({**V800, **V1200, **V2200}, "", "VNSD", "v<149"),
    ({**V600, **V800, **V2200, **V2500}, "2", "VNSD", "set_v=2"),
    ({**V800, **V1200, **V2200, **V2500}, "4", "VNSD", "set_v=4"),
    ({**V800, **V2200, **V2500}, "", "VNSD", ()),
]:
    d.select("Version Set", power_versions(watts, refused), "cd=15,vs={x}", icon="mdi:power-socket", types=types,
             when=when)
d.text_sensor("Version Set", power_versions({**V600, **V800, **V2500}), icon="mdi:power-socket", types="HMG",
              when="dev_n=147")

# 0 W is refused: the VNS* would turn into the 800 W version at the next boot.
# On an HMG from 153, mdp_w is the limit in effect at the moment.
DISCHARGE = "Maximum Discharge Power"
for highest, types, when in [(1500, "VNSA", ()), (2200, "VNSD", "v<149"), (2500, ("HMG", "VNSE3", "VNSD"), NOT_147)]:
    d.number(DISCHARGE, val("mdp_w"), "cd=17,dp={value}", 1, highest, types=types, when=when, **WATTS)
d.sensor(DISCHARGE, val("mdp_w"), **WATTS, types="HMG", when="dev_n=147")  # has no cd=17
# An HMG from 153 does not report what was set, so it is only kept here.
LIMIT = val("mcp_w", rng(0, 2500))
for expr, lowest, highest, types, when in [
    (val("$cp"), 0, 2500, "HMG", "v>=153"),
    (LIMIT, 300, 1500, "VNSA", "v>=150"), (LIMIT, 0, 1500, "VNSA", ()),
    (LIMIT, 300, 2500, ("VNSE3", "VNSD"), ["VNSE3:v>=150", "VNSD:v>=149.2"]),
    (LIMIT, 0, 2200, "VNSD", "v<149"), (LIMIT, 0, 2500, ("HMG", "VNSE3", "VNSD"), ()),
]:
    d.number("Maximum Charging Power", expr, "cd=16,cp={value}", lowest, highest, types=types, when=when,
             always=expr is not LIMIT, **WATTS)
# 88 is sent as 0, as the app does.
for highest, types in [(90, "HMG"), (88, VNS)]:
    d.number("Depth of Discharge", val("dod", rng(30, highest)), "cd=56,dod={dod?88=0;30~90}", 30, highest, unit="%",
             device_class="battery", types=types)
# Firmware 150 (not HMG). The limit is only accepted together with "on", so
# it can only be changed while peak shaving is on.
d.switch("Peak Shaving", val("peak_status", eq("1", "0")), "cd=63,as=1,vv={peak_power|2000}", "cd=63,as=0",
         icon="mdi:transmission-tower-import")
d.number("Peak Shaving Power", val("peak_power"), "cd=63,as={peak_status?1=1},vv={value}", 0, 20000, unit="W",
         device_class="power", icon="mdi:flash-alert")

# --- switches ---
# The port is only taken after api.
LOCAL_API = "cd=30,api={api}[,port={port}]"
d.switch("Local API Enabled", val("api", eq("1", "0")), LOCAL_API, icon="mdi:lan", when="HMG:v>=153")
d.number("Local API Port", val("port"), LOCAL_API, 1, 65535, icon="mdi:numeric", when="HMG:v>=153")
for name, key, command, icon in [
    ("Backup Power", "bac_u", "cd=11,bc={value}", "home-battery"),
    ("Status LED", "led", "cd=59,led={value}", "led-on"),
    ("Bluetooth Advertising", "bl", "cd=55,adv={value}", "bluetooth"),
]:
    d.switch(name, val(key, eq("1", "0")), command, icon="mdi:" + icon)
d.switch("Surplus Feed-in", val("fu", part(0), eq("1", "0")), "cd=43,full_d={fu#0}",
         icon="mdi:transmission-tower-export")

d.button("Refresh", "cd=1", icon="mdi:refresh", **OFF)
# rs=1 would clear the certificates, too.
d.button("Factory Reset", "cd=5,rs=2", icon="mdi:delete-forever", **OFF)
d.button("Restart", "cd=28", icon="mdi:restart", when="HMG:v>=151", **OFF)
d.button("Sync Time", "cd=4,yy={@Y},mm={@m},rr={@d},hh={@H},mn={@M}", icon="mdi:clock-sync", **OFF)
d.button("Get CT Power", "cd=19", icon="mdi:current-ac", **OFF)
d.button("Phase Diagnosis", "cd=18,seq_check", icon="mdi:sine-wave", **OFF)

# --- schedule ---
# tim_N = h|m|h|m|days|W|on, W < 0 charges. A slot never stored has
# leftovers (255|0|255|255|0|13878|0): sent as 00:00, all days, 0 W. The
# device needs HH:MM.
for n in range(10):
    key, name = f"tim_{n}", f"Time Period {n} "
    PERIOD = "cd=3,md=1,nm=%d,bt={tim_%d#t0|00:00},et={tim_%d#t2|00:00},wk={tim_%d#4?0~127;*=127}," \
             "vv={tim_%d#5?-2500~2500;*=0},as={tim_%d#6?1=1;*=0}" % ((n,) * 6)
    d.text(name + "Time From", val(key, time_parts(0)), PERIOD, pattern=TIME_PATTERN, max_length=5)
    d.text(name + "Time To", val(key, time_parts(2)), PERIOD, pattern=TIME_PATTERN, max_length=5)
    d.switch(name + "Enabled", val(key, part(6), eq("1", "0")), PERIOD, icon="mdi:clock-time-four-outline")
    d.number(name + "Power", val(key, part(5), rng(-2500, 2500)), PERIOD, -2500, 2500, **WATTS)
    d.text(name + "Weekday", val(key, part(4), DAYS), PERIOD, pattern=DAYS_PATTERN, max_length=7)

network(VENUS.message("network", poll="cd=26", interval=300, requires=["ip", "gate"]))

# --- battery ---
bms = VENUS.message("bms", poll="cd=14", requires=["b_ver", "b_soc", "b_tp1", "b_vo1"], optional="bms")
CELLS = [f"b_vo{i}" for i in range(1, 17)]
for i, key in enumerate(CELLS):
    bms.sensor(f"Cell Voltage {i + 1}", val(key), **MILLIVOLT, **OFF)
for how, name in [("min", "Min Cell Voltage"), ("max", "Max Cell Voltage"), ("spread", "Cell Voltage Difference"),
                  ("average", "Average Cell Voltage")]:
    bms.sensor(name, val(CELLS, combine(how, ignore_zero=True), *[ROUND] * (how == "average")), **MILLIVOLT, **OFF)
# Whole degrees on the HMG, tenths on the others; b_tem is always in degrees.
for name, key in [*[(f"Cell Temperature {i}", f"b_tp{i}") for i in range(1, 5)], ("BMS MosfetTemp", "b_mot")]:
    bms.sensor(name, val(key), **TEMPERATURE, types="HMG", **OFF)
    bms.sensor(name, val(key, mul(0.1)), **TENTHS, types=VNS, **OFF)
bms.sensor("BMS Temperature", val("b_tem"), **TEMPERATURE, **OFF)
bms.sensor("BMS Voltage", val("b_vol", mul(0.01)), **VOLTAGE, **OFF)
bms.sensor("BMS ChargeVoltage", val("b_chv", mul(0.1)), **{**VOLTAGE, "decimals": 1}, **OFF)
bms.sensor("BMS Current", val("b_cur", mul(0.1)), **{**CURRENT, "decimals": 1}, **OFF)
bms.sensor("BMS Soh", val("b_soh", mul(0.1)), decimals=1, types="VNSE3", **OFF)
bms.sensor("BMS Soh", val("b_soh"), types=("HMG", *PV), **OFF)
for name, key in [("Soc", "b_soc"), ("Capacity", "b_cap"), ("FullChargeCapacity", "b_chf"), ("CellCycle", "b_cpc"),
                  ("Error", "b_err"), ("Warning", "b_war"), ("TotalRuntime", "b_ret"), ("EnergyThroughput", "b_ent")]:
    bms.sensor(f"BMS {name}", val(key), **OFF)

# Packs, Venus A and D. Bit n - 1 of mask: pack n is there.
packs = VENUS.message("packs", poll="cd=42,bms_idx=255", requires=["charge_pow", "soc1"], types=PV, optional="packs")
packs.sensor("Pack Charge Power", val("charge_pow"), **POWER, **OFF)
packs.sensor("Pack Discharge Power", val("discharge_pow"), **POWER, **OFF)
for n in range(1, 7):
    there = [f"mask!={2**fewer - 1}" for fewer in range(n)]
    packs.sensor(f"Pack {n} State of Charge", val(f"soc{n}", mul(0.1)), **PERCENT, decimals=1, when=there, **OFF)
    packs.sensor(f"Pack {n} State", val(f"state{n}"), icon="mdi:battery", when=there, **OFF)
    packs.sensor(f"Pack {n} Temperature", val(f"temp{n}", mul(0.1)), **TENTHS, when=there, **OFF)
# The first pack is what cd=14 reports. An absent one answers with zeros. Not
# the single cells: more entities than a device can have.
for n in range(2, 7):
    pack = VENUS.message(f"pack{n}", poll=f"cd=42,bms_idx={n - 1}", requires=[f"BMS({n - 1}): num", "b_vol"],
                         types=PV, optional="packs")
    for name, key, scale, kind in [
        ("Voltage", "vol", 0.01, VOLTAGE), ("Max Cell Voltage", "max_v", 1, MILLIVOLT),
        ("Min Cell Voltage", "min_v", 1, MILLIVOLT), ("Max Temperature", "max_t", 0.1, TENTHS),
        ("Min Temperature", "min_t", 0.1, TENTHS), ("Ambient Temperature", "env", 0.1, TENTHS),
        ("MOSFET Temperature", "mos", 0.1, TENTHS),
    ]:
        pack.sensor(f"Pack {n} {name}", val(key, *[mul(scale)] * (scale != 1)), **kind, when="vol!=0", **OFF)

FAMILIES = [VENUS]
