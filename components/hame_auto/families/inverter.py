"""Micro inverters: HMI."""

from ..table import NEG_IF_POSITIVE, Family, codes, combine, eq, mul, val
from .common import CURRENT, ENERGY, POWER, SIGNAL, TEMPERATURE, VOLTAGE

KWH = {**ENERGY, "unit": "kWh", "decimals": 2}  # counted in 0.01 kWh

HMI = Family("Micro inverter", types=["HMI"], version="ver_s")
d = HMI.message("data", poll="cd=1", requires=["ele_d", "pv1_v", "pv1_i", "pv1_p", "grd_f", "grd_v", "chp_t"])
for period, key in [("Daily", "ele_d"), ("Weekly", "ele_w"), ("Monthly", "ele_m")]:
    d.sensor(f"{period} Energy Generated", val(key, mul(0.01)), **KWH)
# Up to 202 the firmware adds only half of a finished month to ele_s, and that
# sum wraps at 2^18: "wrap" is ele_m + 2 * (ele_s - ele_m) with the wrap undone.
# Doubling can end 0.01 or 0.02 kWh below the last reading.
d.sensor("Total Energy Generated", val("ele_s", mul(0.01)), **KWH, hold=0.025, when="v>=202.1")
d.sensor("Total Energy Generated", val(["ele_s", "ele_m"], combine("wrap"), mul(0.01)), **KWH, hold=0.025,
         when="v<202.1")
for n in range(1, 5):  # 3 and 4 only on the models with four inputs
    d.sensor(f"PV{n} Voltage", val(f"pv{n}_v", mul(0.1)), **{**VOLTAGE, "decimals": 1})
    d.sensor(f"PV{n} Current", val(f"pv{n}_i", mul(0.1)), **{**CURRENT, "decimals": 1})
    d.sensor(f"PV{n} Power", val(f"pv{n}_p"), **POWER)
    d.binary_sensor(f"PV{n} Active", val(f"pv{n}_s", eq("1")), device_class="power")
d.sensor("Grid Frequency", val("grd_f", mul(0.01)), unit="Hz", device_class="frequency", state_class="measurement",
         decimals=2)
d.sensor("Grid Voltage", val("grd_v", mul(0.1)), **{**VOLTAGE, "decimals": 1})
d.binary_sensor("Grid Connected", val("grd_s", eq("1")), device_class="connectivity")
d.sensor("Grid Output Power", val("grd_o"), **POWER)
d.sensor("Chip Temperature", val("chp_t"), **TEMPERATURE)
d.sensor("Error Type", val("err_t"), icon="mdi:alert-circle")
d.sensor("Error Count", val("err_c"), icon="mdi:counter")
d.sensor("Error Details", val("err_d"), icon="mdi:information-outline")
d.sensor("Firmware Version", val("ver_s"), icon="mdi:chip")
d.text_sensor("FC41D Firmware", val("fc4_v"), icon="mdi:chip")
d.sensor("Bluetooth Signal", val("ble_s"))
# Some firmware leaves out the minus sign.
d.sensor("WiFi RSSI", val("wif_r", NEG_IF_POSITIVE), **{**SIGNAL, "category": ""})

d.number("Maximum Output Power", val("pl"), "cd=8,p1={value}", 0, 800, unit="W")
d.select("Mode", val("mpt_m", codes({"0": "Default", "1": "B2500 Boost", "2": "Reverse Current Protection"},
                                    default="Default")), "cd=11,p1={value}", icon="mdi:cog")
d.switch("Grid Connection Ban", val("gc", eq("1", "0")), "cd=22,p1={value}", icon="mdi:transmission-tower-off")

FAMILIES = [HMI]
