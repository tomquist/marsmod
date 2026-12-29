"""The device tables of hame_auto: the packer, the interpreter and the families.

Runs them on the host with g++ (tables_cli.cpp). `pytest tests/hame_auto`.
"""

from pathlib import Path
import re
import shutil
import subprocess

import pytest
import tables

pytestmark = pytest.mark.skipif(shutil.which("g++") is None, reason="needs g++")

table, FAMILIES = tables.load()
V2 = (
    "p1=1,p2=0,w1=12,w2=30,pe=55,vv={vv},sv=3,cs=0,cd=0,am=0,o1=1,o2=0,do=85,lv=200,cj=0,kn=1232,g1=100,g2=99,"
    "b1=0,b2=0,md=0,d1=1,e1=0:0,f1=23:59,h1=200,d2=0,e2=8:5,f2=9:0,h2=80,d3=0,e3=0:0,f3=0:0,h3=0,tc_dis=1,"
    "tl=20,th=21,ws=-55,c0=255,c1=0,m0=65535,m1=12,sg=1,sp=80,st=0,lmo=800,lmi=2000,lmf=0"
)


@pytest.fixture(scope="session")
def binary(tmp_path_factory):
    return tables.build(tmp_path_factory.mktemp("tables"))


@pytest.fixture
def device(binary):
    opened = []

    def open_device(device_type):
        opened.append(tables.Tables(binary, device_type))
        return opened[-1]

    yield open_device
    for d in opened:
        d.close()


def small(**kw):
    f = table.Family("Test", types=["AAA", "AAA-2"], version="v", **kw)
    return f, f.message("data", poll="cd=1", requires=["v"])


def run(tmp_path, family, device_type="AAA-1"):
    return tables.Tables(tables.build(tmp_path, [family]), device_type)


def test_every_family_packs_and_is_found():
    for f in FAMILIES:
        assert f.types and f.messages, f.name
    known = [t for f in FAMILIES for t in f.types]
    assert len(known) == len(set(known))


def test_full_type_wins_and_case_does_not_matter(tmp_path):
    f, m = small()
    m.sensor("Both", table.val("a"))
    m.sensor("Only 2", table.val("b"), types=["AAA-2"])
    d = run(tmp_path, f, "aaa-2")
    assert set(d.feed("v=1,a=1,b=2")["entities"]) == {"sensor/Both", "sensor/Only 2"}
    assert d.ask("type", "AAA-7")["family"] == "Test"
    assert set(d.feed("v=1,a=1,b=2")["entities"]) == {"sensor/Both"}
    assert d.ask("type", "BBB")["family"] is None
    d.close()


def test_a_type_can_have_another_name(tmp_path):
    f = table.Family("Test", types=["AAA", "BBB"], version="v", aliases={"CCC": "BBB"})
    m = f.message("data", poll="cd=1", requires=["v"])
    m.sensor("A", table.val("a"), types=["AAA"])
    m.sensor("B", table.val("a"), types=["BBB"])
    d = run(tmp_path, f, "ccc-0")
    assert set(d.feed("v=1,a=1")["entities"]) == {"sensor/B"}
    d.close()


def test_only_reported_keys_have_entities(tmp_path):
    f, m = small()
    m.sensor("A", table.val("a"))
    m.sensor("Sum", table.val(["a", "b"], table.combine("sum")))
    m.button("Go", "cd=9")
    d = run(tmp_path, f)
    assert set(d.feed("v=1")["entities"]) == {"button/Go"}
    assert d.feed("v=1,a=2,b=3")["entities"]["sensor/Sum"] in (5, "5")
    d.close()


def test_a_number_that_is_text_is_no_reading(tmp_path):
    f, m = small()
    m.sensor("A", table.val("a", table.mul(0.1)))
    m.text_sensor("T", table.val("t"))
    d = run(tmp_path, f)
    for raw, value in [("12", "1.2"), ("-5", "-0.5"), ("1.25", "0.125"), ("nan", None), ("", None), ("1e3", None),
                       ("0x10", None), ("99999999999999999999", None), ("-", None), ("1.2.3", None)]:
        got = d.feed(f"v=1,a={raw}")["entities"]["sensor/A"]
        assert (got if got is None else float(got)) == (value if value is None else float(value)), raw
    assert d.feed("v=1,t=00123")["entities"]["text_sensor/T"] == "00123"
    d.close()


def test_values_go_back_the_way_they_came(tmp_path):
    f, m = small()
    m.text("Time", table.val("a", table.TIME), "a={value}")
    m.text("Padded", table.val("a2", table.TIME_PADDED), "a2={value}")
    m.switch("Bit 2", table.val("b", table.bit(2)), "b={value}")
    m.switch("Masked", table.val("c", table.bit(0, 3), table.bit(1)), "c={value}")
    m.number("Steps", table.val("f"), "f={value}", 0, 100, step=0.1)
    m.number("Tenths", table.val("d", table.mul(0.1)), "d={value}", 0, 10, step=0.5)
    m.text("MAC", table.val("$mac", table.MAC), "m={$mac}", always=True)
    m.text("mac", table.val("$low", table.MAC_LOWER), "m={$low}", always=True)
    m.button("Range", "r={d?-5~20;*=0},{b?5~9;*=0}")
    m.text("Part", table.val("e", table.time_parts(2)), "e={e#t0}/{e#t2}/{e#4}")
    d = run(tmp_path, f)
    d.feed("v=1,a=8:5,a2=8:5,b=1,c=255,d=15,e=1|2|3|4|9,f=7")
    assert d.set("number", "Steps", "50.5") == "f=50.5"
    assert d.set("number", "Steps", "100") == "f=100"
    assert d.set("text", "Time", "07:08") == "a=7:8"
    assert d.set("text", "Padded", "7:08") == "a2=07:08"
    assert d.set("switch", "Bit 2", "ON") == "b=5"
    assert d.set("switch", "Masked", "OFF") == "c=5"
    assert d.set("switch", "Masked", "ON") == "c=7"
    assert d.set("number", "Tenths", "2.4") == "d=25"  # to the step
    assert d.set("number", "Tenths", "10.4") is None
    assert d.set("number", "Tenths", "10") == "d=100"
    assert d.set("text", "MAC", "aa:bb:cc:00:11:2f") == "m=AABBCC00112F"
    assert d.set("text", "mac", "AABBCC00112F") == "m=aabbcc00112f"
    assert d.set("text", "mac", "AABBCC00112G") is None
    d.feed("v=1,a=8:5,a2=8:5,b=1,c=255,d=15,e=1|2|3|4|9")
    assert d.set("button", "Range") == "r=15,0"
    assert d.set("text", "Part", "24:00") is None
    assert d.set("text", "Part", "23:59") == "e=01:02/23:59/9"
    d.close()


@pytest.mark.parametrize("reply", [
    "cd=26,dev_net_info:ip:10.0.0.5,gate:10.0.0.1,mask:255.0.0.0,dns:10.0.0.1,ct_connect_ip:10.0.0.255",
    "dev_net_info:ip:10.0.0.5,gate:10.0.0.1,mask:255.0.0.0,dns:10.0.0.1",
    "net_info=ip:10.0.0.5,gate:10.0.0.1,mask:255.0.0.0,dns:10.0.0.1\r"])
def test_network_settings_come_with_colons(tmp_path, reply):
    f, _ = small()
    n = f.message("network", poll="cd=26", requires=["ip", "gate"])
    n.text_sensor("IP", table.val("ip"))
    n.text_sensor("Gateway", table.val("gate"))
    d = run(tmp_path, f)
    assert d.feed(reply)["entities"] == {"text_sensor/IP": "10.0.0.5", "text_sensor/Gateway": "10.0.0.1"}
    d.close()


def test_equal_entities_are_refused():
    f, m = small()
    m.sensor("A", table.val("a"))
    m.sensor("B", table.val("b"))
    m.sensor("A", table.val("c"))
    with pytest.raises(ValueError, match="twice"):
        table.pack([f], [])


def test_garbage_does_no_harm(binary, device):
    for f in FAMILIES:
        for t in f.types:
            d = device(t)
            for payload in ["", "=", ",,,", "a", "=1", "p1=1,p1", "x" * 3000, ",".join(f"k{i}={i}" for i in range(900))]:
                d.feed(payload)


# --- B2500 ----------------------------------------------------------------


def test_b2500_has_the_entities_of_the_yaml_profile(device):
    """Home Assistant keeps the entities of a B2500 that moves to this image."""
    text = (Path(__file__).parents[2] / "devices" / "b2500-v2.yaml").read_text()
    wanted = set(re.findall(r'^\s+name: "?([^"\n]+?)"?$', text, re.M))
    v2 = next(f for f in FAMILIES if "HMA" in f.types)
    have = {e.name for m in v2.messages for e in m.entities}
    assert wanted - have == set()


def test_b2500_status(device):
    d = device("HMA-1")
    r = d.feed(V2.format(vv=226))
    e = r["entities"]
    assert (r["message"], r["version"]) == ("data", 2260)
    assert float(e["sensor/Battery Percentage"]) == 55
    assert float(e["sensor/Total Output Power"]) == 199
    assert e["sensor/CT Clip Power 1"] is None  # 65535: no reading
    assert e["text/Time Period 2 Start Time"] == "08:05"
    assert e["select/CT Connected Phase"] == "Auto-detect"
    assert float(e["switch/Surplus Feed-in"]) == 0


@pytest.mark.parametrize("device_type", ["HMA-1", "HMB-1"])
@pytest.mark.parametrize("reported,shown", [("vv=226,sv=5", "226.5"), ("vv=212,sv=10", "212.10"), ("vv=226", "226")])
def test_b2500_firmware_version_includes_the_subversion(device, device_type, reported, shown):
    status = V2.format(vv=226).replace("vv=226,sv=3", reported)
    if device_type == "HMB-1":
        status = status.replace("cd=0", "cd=1")
    e = device(device_type).feed(status)["entities"]
    assert e["text_sensor/Firmware Version"] == shown
    assert not {"sensor/Firmware Version", "sensor/Firmware Subversion"} & set(e)


def test_b2500_schedule_sends_every_reported_period(device):
    d = device("HMA-1")
    d.feed(V2.format(vv=226))
    assert d.set("text", "Time Period 2 Start Time", "10:30") == (
        "cd=20,md=0,a1=1,b1=0:0,e1=23:59,v1=200,a2=0,b2=10:30,e2=9:0,v2=80,a3=0,b3=0:0,e3=0:0,v3=0")
    # The next change is on top of the last one, before the battery reported it.
    assert "a2=1,b2=10:30" in d.set("switch", "Time Period 2 Enabled", "ON")
    assert d.set("text", "Time Period 2 Start Time", "25:30") is None


@pytest.mark.parametrize("device_type,version,asked", [
    ("HMA-1", 223, False), ("HMA-1", 226, True), ("HMJ-2", 101, False), ("HMJ-2", 102, True)])
def test_b2500_phase_diagnosis_needs_a_new_firmware(device, device_type, version, asked):
    d = device(device_type)
    d.feed(V2.format(vv=version))
    assert ("ct_diagnosis" in d.polls()) == asked


VENUS = "tot_i=100,tot_o=90,ele_d=1,cel_p=512,cel_c=55,dev_n={version},wor_m=1,mdp_w=2500,cts_m=0"


def test_b2500_meter_and_clock(device):
    d = device("HMA-1")
    d.feed(V2.format(vv=226))
    assert d.set("select", "Meter Type", "CT002") is None  # needs the MAC
    assert d.set("select", "Meter Type", "CT001") == "cd=27,meter=0,mac=000000000000"
    d.set("select", "Meter Type", "TPM2-100CT")
    assert d.set("text", "Meter MAC", "AA:BB:CC:00:11:22") == "cd=27,meter=0,mac=aabbcc001122"
    assert d.set("select", "Meter Type", "TPM2-100CT") == "cd=27,meter=11,mac=aabbcc001122"
    assert d.set("text", "Meter MAC", "AABBCC001133") == "cd=27,meter=11,mac=aabbcc001133"
    d.set("select", "Meter Type", "Shelly Pro 3EM")
    assert d.set("text", "Meter MAC", "AABBCC001144") == ""  # always zeros
    # 2026-01-01 00:05:30 at UTC+1; years from 1900, months from 0.
    assert d.set("button", "Sync Time") == "cd=8,wy=60,yy=125,mm=11,rr=31,hh=23,mn=5,ss=30"
    assert d.set("number", "Time Zone Offset", "62") == "cd=9,wy=60"


@pytest.mark.parametrize(("device_type", "version"), [("HMG-50", 149), ("VNSE3-0", 150), ("VNSA-0", 150)])
def test_venus_meter_mac_goes_with_the_reported_meter(device, device_type, version):
    d = device(device_type)
    status = VENUS.format(version=version)
    d.feed(status + ",c_ratio=0,prc_d=3")
    assert d.set("text", "Meter MAC", "AA:BB:CC:00:11:22") == "cd=18,meter=3,mac=aabbcc001122"
    d.feed(status + ",c_ratio=0,prc_d=1")
    assert d.set("text", "Meter MAC", "AABBCC001133") == ""  # a Shelly Pro 3EM gets zeros


def test_old_venus_meter_mac_goes_with_the_chosen_meter(device):
    d = device("HMG-50")
    d.feed(VENUS.format(version=148) + ",prc_d=3")
    assert d.set("text", "Meter MAC", "AABBCC001122") == ""
    assert d.set("select", "Meter Type", "CT002") == "cd=18,meter=3,mac=aabbcc001122"
    assert d.set("text", "Meter MAC", "AABBCC001133") == "cd=18,meter=3,mac=aabbcc001133"


def test_b2500_old_hmj_firmware_is_offered_only_what_it_takes(device):
    diagnosis = "ct_t=0,phase_t=0,dchrg_t=1,seq_s=0,c0=0,c1=0,c2=0,cp=0,op=0"
    d = device("HMJ-2")
    d.feed(V2.format(vv=110))
    assert d.set("select", "CT Connected Phase", "Phase 1") is None
    assert d.set("select", "CT Connected Phase", "Phase 2") == "cd=22,md=1"
    assert d.set("select", "Meter Type", "SMR-P1") is None
    assert "select/Recharge Mode" not in d.feed(diagnosis)["entities"]
    d.feed(V2.format(vv=117))
    assert d.set("select", "CT Connected Phase", "Phase 1") == "cd=22,md=0"
    assert "select/Recharge Mode" in d.feed(diagnosis)["entities"]


def test_a_reported_end_of_the_day_is_shown(device):
    """Home Assistant refuses a state that does not match the pattern."""
    pattern = tables.common().TIME_PATTERN
    d = device("HMA-1")
    value = d.feed(V2.format(vv=226).replace("f1=23:59", "f1=24:0"))["entities"]["text/Time Period 1 End Time"]
    assert value == "24:00" and re.fullmatch(pattern, value)
    assert re.fullmatch(pattern, "7:05") and not re.fullmatch(pattern, "24:01")


def test_b2500_v1_commands(device):
    d = device("HMB-1")
    d.feed(V2.format(vv=138).replace("cd=0", "cd=1"))
    assert d.set("switch", "Output 2 Enabled", "ON") == "cd=4,md=3"
    assert d.set("switch", "Output 1 Enabled", "OFF") == "cd=4,md=2"
    assert d.set("number", "Battery Output Threshold", "300") == "cd=6,md=300"


@pytest.mark.parametrize("device_type,version,old", [
    ("HMB-1", 140, True), ("HMB-1", 141, False), ("HMA-1", 214, True), ("HMK-1", 215, False), ("HMJ-1", 108, True),
    ("HMJ-1", 110, False)])
def test_old_b2500_firmware_gets_the_old_codes(device, device_type, version, old):
    d = device(device_type)
    d.feed(V2.format(vv=version))
    assert d.set("select", "Charging Mode", "Fully Charge Then Discharge") == f"cd={3 if old else 17},md=1"
    assert d.set("number", "Discharge Depth", "80") == f"cd={5 if old else 19},md=80"
    if device_type != "HMB-1":
        assert d.set("switch", "Adaptive Mode", "ON") == f"cd={4 if old else 18},md=1"
        assert d.set("number", "Time Period 1 Output Value", "300").startswith(f"cd={7 if old else 20},md=0,a1=")


def test_entities_saved_before_the_old_codes_keep_theirs():
    """A module that learned them with one code shows the first alternative
    after its update, until it has learned again."""
    for family in FAMILIES:
        first = {}
        for m in family.messages:
            for e in m.entities:
                first.setdefault((e.kind, e.name), e.command)
        if family.name.startswith("B2500"):
            commands = {name: command for (_, name), command in first.items()}
            assert commands["Discharge Depth"] == "cd=19,md={value}"
            assert commands["Charging Mode"] == "cd=17,md={value}"
            if "HMA" in family.types:
                assert commands["Adaptive Mode"] == "cd=18,md={value}"
                assert commands["Time Period 1 Enabled"].startswith("cd=20,")


def test_only_a_b2500_is_asked_with_cd28(device):
    """cd=28 is a harmless request on a B2500 and restarts a Venus."""
    for f in FAMILIES:
        polls = {m.poll for m in f.messages}
        assert "cd=28" not in polls or set(f.types) <= {"HMA", "HMF", "HMK", "HMJ"}


# --- others ---------------------------------------------------------------


@pytest.mark.parametrize("ele_s,ele_m,total", [(1000, 200, 18.0), (100, 262100, 2621.0 + 2 * 1.44), (150, 200, 2.0)])
def test_inverter_total_energy_of_old_firmware(device, ele_s, ele_m, total):
    d = device("HMI-1")
    status = "ele_d=1,ele_w=2,ele_m={},pv1_v=1,pv1_i=1,pv1_p=1,grd_f=5000,grd_v=2300,chp_t=30,ele_s={},ver_s={}"
    e = d.feed(status.format(ele_m, ele_s, 120))["entities"]
    assert float(e["sensor/Total Energy Generated"]) == pytest.approx(total)
    e = d.feed(status.format(ele_m, ele_s, 203))["entities"]
    assert float(e["sensor/Total Energy Generated"]) == pytest.approx(ele_s / 100)


def test_options():
    """`type:` and `extras:` are checked against the tables."""
    cv = pytest.importorskip("esphome.config_validation")
    import importlib.util
    import sys

    spec = importlib.util.spec_from_file_location(
        "hame_auto_component", tables.COMPONENT / "__init__.py", submodule_search_locations=[str(tables.COMPONENT)])
    component = sys.modules[spec.name] = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(component)
    everything = component.FAMILY_FILES

    def check(**config):
        return component._check_families({"families": everything, "extras": [], **config})

    for _ in range(2):  # the families' module must not replace the function that loads them
        check(type="HMG-50", extras=["bms"])
    for bad in [{"type": "XYZ-1"}, {"extras": ["nothing"]}, {"type": "HMG-50", "families": ["b2500"]},
                {"extras": ["bms"], "families": ["b2500"]}]:
        with pytest.raises(cv.Invalid):
            check(**bad)


def test_lifecycle(tmp_path):
    result = subprocess.run([tables.build_lifecycle(tmp_path)], capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr
