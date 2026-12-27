"""What several families share."""

from ..table import MAC_LOWER, codes, val

POWER = {"unit": "W", "device_class": "power", "state_class": "measurement"}
ENERGY = {"unit": "Wh", "device_class": "energy", "state_class": "total_increasing", "monotonic": True}
PERCENT = {"unit": "%", "device_class": "battery", "state_class": "measurement"}
TEMPERATURE = {"unit": "°C", "device_class": "temperature", "state_class": "measurement"}
SIGNAL = {"unit": "dBm", "device_class": "signal_strength", "state_class": "measurement", "category": "diagnostic"}
VOLTAGE = {"unit": "V", "device_class": "voltage", "state_class": "measurement", "decimals": 2}
CURRENT = {"unit": "A", "device_class": "current", "state_class": "measurement", "decimals": 2}
CELL = {"unit": "V", "device_class": "voltage", "state_class": "measurement", "decimals": 3}

# Devices report 24:00 as an end, too. It cannot be set.
TIME_PATTERN = "([01]?[0-9]|2[0-3]):[0-5][0-9]|24:00"
DAYS_PATTERN = "0?1?2?3?4?5?6?"
MAC_PATTERN = "([0-9A-Fa-f]{2}[:-]?){5}[0-9A-Fa-f]{2}"

# The meters a device can be told to use, as reported in ct_t.
CT_TYPES = {
    "1": "CT001", "2": "CT001.5", "3": "CT002", "4": "Shelly Pro 3EM", "5": "P1 Meter", "6": "CT003",
    "7": "Shelly EM Gen3", "8": "Shelly Pro EM50", "9": "EcoTracker", "10": "SMR-P1", "11": "SMR-IR",
    "12": "SMR-TIC", "13": "TPM2-100CT",
}


def meter_mac(message, command, case=MAC_LOWER, key="$meter", **kw):
    """The meter's MAC for a meter type select ({$mac} in its commands). The
    devices do not report it, so it is only kept here until a restart. After
    the type was chosen here ($meter) or reported (`key`), a new MAC is sent with
    it, except to a Shelly Pro 3EM (1), which gets zeros."""
    command = command.format(meter="{" + key + "?0=0;2~99}", mac="{$mac}")
    message.text("Meter MAC", val("$mac", case), f"[{command}]", pattern=MAC_PATTERN, max_length=17, always=True,
                 category="config", icon="mdi:network-outline", **kw)


def network(message, key_ct="ct_connect_ip"):
    """IP address, gateway, ... of the device."""
    for name, key, icon, disabled in [
        ("IP Address", "ip", "mdi:ip-network", False),
        ("Gateway", "gate", "mdi:router-network", True),
        ("Subnet Mask", "mask", "mdi:ip-network-outline", True),
        ("DNS Server", "dns", "mdi:dns", True),
        ("CT Connect IP", key_ct, "mdi:current-ac", True),
    ]:
        message.text_sensor(name, val(key), icon=icon, disabled=disabled, category="diagnostic")
