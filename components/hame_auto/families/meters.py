"""Smart meters: CT002 (HME-2, HME-4, TPM-CN, TPM2-0) and the CT003 meter
readers (HME-3, HME-5, SMR-0 P1, SMR-1 infrared, SMR-2 TIC)."""

from ..table import Family, KWH, bit, codes, combine, mul, ne, val
from .common import CURRENT, ENERGY, POWER, SIGNAL, VOLTAGE

READERS = ("SMR", "HME-3", "HME-5")
HIDDEN = {"disabled": True}
COUNTER = {"icon": "mdi:counter", "disabled": True}

METER = Family("Smart meter", types=["HME", "HME-4", "TPM", "TPM2", *READERS], version="ver_v")
d = METER.message("data", poll="cd=1", requires=["pwr_t"])
for phase in "123":  # 16 bits on the HME-4: wraps beyond 32767 W
    d.sensor(f"Phase {phase} Power", val("pwr_" + "abc"[int(phase) - 1]), **POWER)
d.sensor("Total Power", val("pwr_t"), **POWER)

# One bit per phase; 255 until it is first set. It is set as 0 to 7, but
# changing one bit of 255 gives 248 to 254. Never send cd=5 to the readers: it
# configures the attached utility meter there.
for phase in range(3):
    name, reversed_ = f"Phase {phase + 1} Measurement Reversed", val("cur_d", bit(0, 3), bit(phase))
    d.switch(name, reversed_, "cd=5,p1={value}", **HIDDEN, types=("HME", "HME-4", "TPM"))
    d.switch(name, reversed_, "cd=5,dir={value}", **HIDDEN, types="TPM2")
    d.binary_sensor(name, reversed_, **HIDDEN, types=READERS)

d.button("Refresh", "cd=1", icon="mdi:refresh", **HIDDEN)
d.button("Factory Reset", "cd=11", icon="mdi:delete-forever", **HIDDEN)
d.button("Hardware Reset", "cd=8", icon="mdi:restart-alert", **HIDDEN)
d.sensor("Slave Count", val("slv_n"), **COUNTER)
# The states without a name are shown as reported.
d.text_sensor("Bluetooth State", val("ble_s", codes({
    "0": "Initial", "1": "1", "2": "Advertising", "3": "3", "4": "4", "5": "Connected", "6": "Disconnected",
    "7": "Not initialised"})))
d.sensor("WiFi RSSI", val("wif_r"), **{**SIGNAL, "category": ""})
d.text_sensor("FC41D Firmware", val("fc4_v"))
d.sensor("Firmware Version", val("ver_v"))
d.text_sensor("WiFi Status", val("wif_s", codes({
    "0": "Disconnected", "1": "1", "2": "Connected", "3": "No access point"})))

# In 0.1 Wh: the import register on SML meters, import minus export on P1 ones
# (it can fall). 0 while there is no reading, e.g. without the P1 cable; the
# combine() of one key leaves that out.
d.sensor("Total Energy", val("eng_t", combine("sum", ignore_zero=True), mul(0.1)), unit="Wh", device_class="energy",
         state_class="total", decimals=1, types=READERS)
d.sensor("Meter Number", val("smt_n"), **COUNTER, types=READERS)
d.binary_sensor("P1 Device Connected", val("har_f", ne("0")), device_class="connectivity", types=READERS)
for name, key in [("P1", "sof_f"), ("Infrared", "irs_f"), ("Phase", "pwr_f")]:
    d.sensor(f"{name} Read Status", val(key), **HIDDEN, types=READERS)

# HME-4 from 124. Never poll cd=30: 124 answers it like cd=31.
m = METER.message("measurements", poll="cd=31", requires=["cd=31", "va"], when="v>=124", types="HME-4")
for phase, p in zip("123", "abc"):
    m.sensor(f"Phase {phase} Voltage", val("v" + p), **{**VOLTAGE, "decimals": 0})
    m.sensor(f"Phase {phase} Current", val("i" + p), **CURRENT)
    m.sensor(f"Phase {phase} Reactive Power", val("fvar" + p), unit="var", device_class="reactive_power",
             state_class="measurement", **HIDDEN)
for phases, key in [("1-2", "uab"), ("2-3", "ubc"), ("3-1", "uca")]:
    m.sensor(f"Phase {phases} Voltage Angle", val(key), unit="°", state_class="measurement", icon="mdi:angle-acute",
             **HIDDEN)

# The counters restart from 0 with the meter, and read up to 1 kWh too high for
# a moment after each whole kWh. Its own totals (kwh, n_kwh) are added wrongly.
e = METER.message("energy", poll="cd=32", interval=300, requires=["cd=32", "kwh_a"], when="v>=124", types="HME-4")
for direction, key in [("Positive", "kwh_"), ("Negative", "n_kwh_")]:
    for phase, p in zip("123", "abc"):
        e.sensor(f"Phase {phase} {direction} Energy", val(key + p, KWH), **ENERGY, hold=1050, **HIDDEN)
    e.sensor(f"Total {direction} Energy", val([key + p for p in "abc"], KWH, combine("sum")), **ENERGY, hold=1050,
             **HIDDEN)

# Unit not known; cd=19 does not exist on the HME. The answer to a write has ret.
c = METER.message("phase_energy", poll="cd=19", interval=300, requires=["ca", "cb", "cc", "da", "db", "dc"],
                  excludes=["ret"], types=("TPM", "TPM2"))
for name, key in [("Charge", "c"), ("Discharge", "d")]:
    for phase, p in zip("123", "abc"):
        c.sensor(f"Phase {phase} {name}", val(key + p), **COUNTER)

FAMILIES = [METER]
