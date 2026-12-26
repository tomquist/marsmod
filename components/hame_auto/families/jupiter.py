"""Jupiter E (HMN), C (HMM) and C Plus (JPLS). `dev_n` is the EMS version."""

from ..table import DAYS, Family, INT8, NEG, bit, codes, combine, eq, mul, part, time_parts, val
from .common import (CT_TYPES, CURRENT, DAYS_PATTERN, PERCENT, POWER, SIGNAL, TEMPERATURE, TIME_PATTERN,
                     VOLTAGE, meter_mac, network)

KWH = {"unit": "kWh", "device_class": "energy", "state_class": "total_increasing", "monotonic": True, "decimals": 2}
HIDDEN = {"disabled": True}

JUPITER = Family("Jupiter", types=["HMN", "HMM", "JPLS"], version="dev_n")
data = JUPITER.message("data", poll="cd=1", requires=["ele_d", "cel_c", "wor_m", "tim_4", "dev_n"])

# Counters in 10 Wh. ele_d is what the panels produced, not what was charged.
data.sensor("Daily Power Generation", val("ele_d", mul(0.01)), **KWH, icon="mdi:solar-power-variant")
for name, key in [("Monthly Charging Capacity", "ele_m"), ("Yearly Charging Capacity", "ele_y"),
                  ("Daily Discharge Capacity", "grd_d"), ("Monthly Discharge Capacity", "grd_m")]:
    data.sensor(name, val(key, mul(0.01)), **KWH)
for n in range(1, 5):
    data.sensor(f"PV{n} Power", val(f"pv{n}_p"), **POWER)
    data.binary_sensor(f"PV{n} Active", val(f"pv{n}_s", eq("1")), device_class="power")
data.sensor("Combined Power", val("grd_o"), **POWER)
data.sensor("Battery Energy", val("cel_p", mul(0.01)), unit="kWh", device_class="energy_storage",
            state_class="measurement", decimals=2)
data.sensor("Battery SOC", val("cel_c"), **PERCENT)
data.sensor("Battery Packs", val("total_b"), state_class="measurement", icon="mdi:battery-high")
data.sensor("WiFi Signal Strength", val("wif_s", NEG), **SIGNAL)
data.sensor("Alarm Code", val("ala_c"), icon="mdi:alert")
for name, key in [("Working Status", "grd_t"), ("CT Status", "gct_s"), ("Error Code", "err_t"),
                  ("Auto Switch Working Mode", "cts_m"), ("HTTP Server Type", "htt_p"), ("Phase Type", "phase_t"),
                  ("EMS Version", "dev_n"), ("BMS Version", "dev_b"), ("MPPT Version", "dev_m"),
                  ("Inverter Version", "dev_i")]:
    data.sensor(name, val(key))
data.sensor("Screen Version", val("dev_t"), **HIDDEN)
data.sensor("Shelly Port", val("shelly_p"), icon="mdi:lan", **HIDDEN)
data.sensor("Phase Diagnosis Status", val("seq_s"), icon="mdi:sine-wave", **HIDDEN)
data.text_sensor("Battery Working Status", val("cel_s", codes({
    "0": "Keep Level", "1": "Charging", "2": "Discharging"}, default="Unknown")), icon="mdi:battery")
data.text_sensor("CT Type", val("ct_t", codes(CT_TYPES)))
data.text_sensor("WiFi Name", val("ssid"), icon="mdi:wifi")

data.select("Working Mode", val("wor_m", codes({"1": "Automatic", "2": "Manual", "5": ("AI", ",nl=1")},
                                               default="Automatic")), "cd=2,md={value}{x}", icon="mdi:cog")
data.select("Recharge Mode", val("dchrg", codes({"0": "Single Phase", "1": "Three Phase"}, default="Single Phase")),
            "cd=16,dchrg={value}", icon="mdi:flash")
# Reported as 1 or 3 when on, and set as full_d.
data.switch("Surplus Feed-in", val("ful_d", bit(0)), "cd=13,full_d=1", "cd=13,full_d=0",
            icon="mdi:transmission-tower-export")
data.number("Depth of Discharge", val("dod"), "cd=56,dod={value}", 30, 90, unit="%", device_class="battery",
            when="v>=140")
# The app shows the reverse, as "Bluetooth Lock".
data.switch("Bluetooth Advertising", val("bl", eq("1", "0")), "cd=57,adv={value}", icon="mdi:bluetooth",
            when="v>=141")

# The meter: its MAC first, then its type; neither is reported (ct_t has other
# codes). The Shelly Pro 3EM takes no MAC, the CT001 can do without.
meter_mac(data, "cd=16,meter={meter},mac={mac}", **HIDDEN)
data.select("Meter Type", val("$meter", codes({
    "0": ("CT001", "{$mac|000000000000}"), "1": ("Shelly Pro 3EM", "000000000000"),
    **{str(code): (label, "{$mac}") for code, label in enumerate((
        "P1 Meter", "CT002", "CT003", "Shelly EM Gen3", "Shelly Pro EM50", "EcoTracker", "SMR-P1", "SMR-IR",
        "SMR-TIC", "TPM2-100CT"), 2)},
})), "cd=16,meter={value},mac={x}", icon="mdi:meter-electric", always=True, **HIDDEN)

# tim_N is start h|m|end h|m|days|power|enabled. md repeats the working mode,
# which this command also sets. A period never set reports 255 as its days.
for n in range(5):
    key = f"tim_{n}"
    schedule = (f"cd=3,md={{wor_m?2=2;5=5;*=1}},nm={n},bt={{{key}#t0}},et={{{key}#t2}},wk={{{key}#4?0~127;*=127}},"
                f"vv={{{key}#5}},as={{{key}#6}}")
    name = f"Time Period {n} "
    data.text(name + "Time From", val(key, time_parts(0)), schedule, pattern=TIME_PATTERN, max_length=5)
    data.text(name + "Time To", val(key, time_parts(2)), schedule, pattern=TIME_PATTERN, max_length=5)
    data.text(name + "Weekday", val(key, part(4), DAYS), schedule, pattern=DAYS_PATTERN, max_length=7)
    data.number(name + "Power", val(key, part(5)), schedule, 0, 800, unit="W", icon="mdi:flash")
    data.switch(name + "Enabled", val(key, part(6), eq("1", "0")), schedule, icon="mdi:clock-time-four-outline")

data.button("Phase Diagnosis", "cd=16,seq_check", icon="mdi:sine-wave", **HIDDEN)
# Wakes a pack that stopped responding.
data.button("Battery Pack Recovery", "cd=20,number_as", icon="mdi:battery-sync", types="JPLS", when="v>=135", **HIDDEN)
data.button("Refresh", "cd=1", icon="mdi:refresh", **HIDDEN)
data.button("Factory Reset", "cd=5,rs=2", icon="mdi:delete-forever", **HIDDEN)
data.button("Sync Time", "cd=4,yy={@Y},mm={@m},rr={@d},hh={@H},mn={@M}", icon="mdi:clock-sync", **HIDDEN)

net = JUPITER.message("network", poll="cd=26", interval=300, requires=["ip"])
network(net)
net.entities[0].disabled = True  # as in hm2mqtt: little is known about its reply

bms = JUPITER.message("bms", poll="cd=14", requires=["soc", "b_vol", "b_cur", "vol0", "b_temp0"], optional="bms")
MILLIVOLT = {"unit": "mV", "device_class": "voltage", "state_class": "measurement", **HIDDEN}
# Three volN per pack: the cells' numbers (lowest << 8 | highest, by
# observation), the highest and the lowest voltage. 0 for packs not there.
for pack in range(4):
    name = f"External Battery {pack} " if pack else "Internal Battery "
    cells, high, low = (f"vol{pack * 3 + i}" for i in range(3))
    bms.sensor(name + "Cell With Highest Voltage", val(cells, bit(0, 8)), **HIDDEN)
    bms.sensor(name + "Cell With Lowest Voltage", val(cells, bit(8, 8)), **HIDDEN)
    bms.sensor(name + "Highest Cell Voltage", val(high), **MILLIVOLT)
    bms.sensor(name + "Lowest Cell Voltage", val(low), **MILLIVOLT)
    bms.sensor(name + "Cell Voltage Difference", val([high, low], combine("spread")), **MILLIVOLT)

V1 = {**VOLTAGE, "decimals": 1}
A1 = {**CURRENT, "decimals": 1}
TENTH = mul(0.1)
for name, key, op, kind in [
    *((f"Cell Temperature {i + 1}", f"b_temp{i}", INT8, TEMPERATURE) for i in range(4)),
    ("BMS Soc", "soc", None, PERCENT),
    ("BMS Soh", "soh", None, {}),
    ("BMS Capacity", "b_cap", None, {"unit": "Wh", "device_class": "energy_storage", "state_class": "measurement"}),
    ("BMS Voltage", "b_vol", mul(0.01), VOLTAGE),
    ("BMS Current", "b_cur", TENTH, A1),
    ("BMS Temperature", "b_temp", TENTH, {**TEMPERATURE, "decimals": 1}),  # signed as it is
    ("BMS ChargeVoltage", "bms:c_vol", TENTH, V1),
    ("BMS ChargeCurrentLimit", "c_cur", TENTH, A1),
    ("BMS DischargeCurrentLimit", "d_cur", TENTH, A1),
    ("BMS Error", "b_err", None, {}), ("BMS Warning", "b_war", None, {}),
    ("BMS Error2", "b_err2", None, {}), ("BMS Warning2", "b_war2", None, {}),
    ("BMS BmsNumber", "b_num", None, {}),  # packs
    ("BMS MosfetTemp", "mos_t", INT8, TEMPERATURE), ("BMS EnvTemp", "env_t", INT8, TEMPERATURE),
    ("MPPT Temperature", "m_temp", INT8, TEMPERATURE),
    ("MPPT Error", "m_err", None, {}), ("MPPT Warning", "m_war", None, {}),
    ("Inverter Temperature", "i_temp", INT8, TEMPERATURE),
    ("Inverter Error", "i_err", None, {}), ("Inverter Warning", "i_war", None, {}),
    ("Grid Voltage", "g_vol", TENTH, V1), ("Grid Current", "g_cur", TENTH, A1), ("Grid Power", "g_power", None, POWER),
    ("Grid Power Factor", "g_pf", None, {"unit": "%", "device_class": "power_factor", "state_class": "measurement"}),
    ("Grid Frequency", "g_fre", mul(0.01), {"unit": "Hz", "device_class": "frequency", "state_class": "measurement",
                                            "decimals": 2}),
]:
    bms.sensor(name, val(key, *([op] if op else [])), **kind, **HIDDEN)
for n in range(1, 5):
    for i, (what, kind) in enumerate([("Voltage", V1), ("Current", A1), ("Power", {**POWER, "decimals": 1})]):
        bms.sensor(f"MPPT PV{n} {what}", val(f"pv{n}", part(i), TENTH), **kind, **HIDDEN)

FAMILIES = [JUPITER]
