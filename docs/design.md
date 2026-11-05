# ESPHome on the B2500 Wi-Fi module: investigation and plan

> **About these notes.** They were written while the project was getting
> started, first in the esphome-b2500 repository (as an add-on to its ESP32
> firmware) and alongside the hm2500 research repository, whose firmware
> emulator became [marsemu](https://github.com/tomquist/marsemu). References
> to commits, branches and paths in those repositories are historical. The
> code now lives here: `components/`, `devices/`, `examples/`, `tools/` and
> `tests/` of this repository.


Status: software built, not yet run on hardware. Written 2026-11-01,
updated 2026-11-02.

**Progress (2026-11-02).** The work so far is in tomquist/esphome-b2500,
branch `claude/compassionate-ptolemy-6sqype`:

- **`bk72xx_ble_server`**: a GATT server for the BK7231N (§5.6).
- **`hame_at`**: the AT emulator (§4/§5.1) with local MQTT, cloud forwarding
  (§5.3, on by default) and HTTP routing.
- **`examples/fc41d/`**: the Phase 2a BLE spike and the module firmware.
- **`tools/fc41d_mcu_sim.py`**: plays the MCU for bench tests.

Both examples compile for `generic-bk7231n-qfn32`. The module firmware uses
41 KB static RAM and 886 KB flash, i.e. 82% of the app partition, so flash
is tight. The host tests cover the engine, the emulator, the MQTT codec and
the cloud link.

**Corrections from the firmware emulator (2026-11-03).** Branch
`claude/clever-fermi-m8nfb5` runs the real MCU images (all B2500
generations) against an FC41D model. That showed the firmware depends on
details this plan's §4 got wrong or missed:

- `+QHTTPGET` must come about 300 ms after `OK`. Sent at once, the B2500
  retries every 15 s, blocking the module for 10 s each time, and loses its
  CT meter.
- The clock reply needs its trailing `04_0_0_0`, and `getDeviceFire` carries
  the output limits; answer these as Marsrelay does.
- Announce Wi-Fi only once the MCU has been idle for 2.5 s, and send
  `GOT_IP` 300 ms later.
- `AT+QVERSION` includes the build date (`...HM.bin_202409090159`).
- `AT+QSSLCERT?` lists `"<kind>",<exists>` per kind in one block.
  - There's no checksum from module builds 202406141323 and 202409090159;
    later builds append one.
  - The B2500 looks for `"User Key",1`.
  - The CT meters compare the whole reply.
- `AT+QGETWIFISTATE` uses the `key=value` form.
- Payload commands are length-prefixed and may be binary.
- Sockets are needed for the CT meter path.

All of this is applied in `hame_at` (esphome-b2500 `8201b9b`, `b44e34c`). It is still a
model, not a capture: Phase 0 remains the check.

Found on the way: LibreTiny's `MbedTLSClient` does not link on Beken
(`undefined reference to mbedtls_net_set_nonblock`).
- The BDK's mbedTLS port has the function commented out in 3.0.33 and 3.0.78
  alike.
- Realtek AmebaZ provides it as a fixup; Beken does not (LibreTiny v1.14.0).
- `hame_at` ships a weak definition.
- An upstream issue is drafted (related: libretiny-eu/libretiny#184).

Still open:

- everything that needs hardware: Phase 0 captures, RAM with TLS and BLE,
  and the 24 h soak;
- the `b2500` transport split (§5.2);
- the C++ port of hm2mqtt's decoding (§5.3).

Inspiration: [RAR/esphome-rippleon-ev](https://github.com/RAR/esphome-rippleon-ev),
which replaced the Wi-Fi module firmware of a Rippleon EV charger with ESPHome.

## 1. Verdict

**It's feasible, and the B2500 is about as good a match for the Rippleon
approach as you could hope for: it is built from the same two chips.**

| | Rippleon ROC001 | B2500 (all generations) |
|---|---|---|
| Main MCU | Nations N32G45x | Nations **N32G452** RCL7 (this repo's README, `pics/`) |
| Wi-Fi/BLE | Quectel **FC41D** (BK7231N) | Quectel **FC41DAGMD** (BK7231N) |
| MCU ↔ module | Quectel AT over UART | Quectel AT over UART (format strings in every firmware image) |

As with the Rippleon, we would **not touch the N32G452** (BMS, inverter
control and safety logic stay stock). We would reflash only the FC41D with
ESPHome (LibreTiny `bk72xx`). It would then **pretend to be Quectel's AT
firmware** towards the MCU, while serving Home Assistant directly over the
ESPHome native API.

That makes the battery talk to Home Assistant directly, with no cloud, no BLE
proxy ESP32, and no hm2mqtt/hame-relay in between. It also adds proper OTA
for the module.

**The firmware family is uniform, which makes this more attractive.** The same
AT command set (`AT+QMT*`, `AT+QBLE*`, `AT+QHTTP*`, `AT+QIOPEN`) appears in
every image under `firmware/downloads/`: HMB (B2500 v1), HMA/HMK/HMF (v2), HMJ
(v3), HMG (Venus), and HMM/HMN (Jupiter). One AT-emulation core could
in principle serve the whole product line; only the "what does the payload mean"
layer differs per device.

**End goal (2026-11-03):** an FC41D replacement with full Home Assistant
integration for all Marstek devices that use the module. The B2500 comes
first, as the proof of concept; the rest is Phase 6.

**Biggest risks:**

1. The physical access and flashing procedure. Nobody has publicly reflashed a
   B2500's module yet (web search, 2026-11-01).
   - It is mitigated by the FC41D sitting on a **pluggable daughterboard**
     (§3), which may let us flash it off the main board.
   - A possible **no-open install** exists via the module's own unsigned OTA
     on 202409 module firmware (§6, Phase 5). That route is unverified.
2. Keeping phone-app BLE. ESPHome has no BLE for BK72xx, but LibreTiny already
   compiles and links Beken's BLE stack for the BK7231N, including a GATT
   server API. It needs a custom component and a spike (§5.6, Phase 2a).
3. The amount of AT surface to emulate faithfully. It is large but bounded and
   documented; see §4.

## 2. What the Rippleon project did (the pattern we copy)

- Flashed the FC41D's BK7231N **over UART only** with `ltchiptool`. The FC41D
  main UART pads 19/20 are also the link to the MCU. The procedure is "CEN-tied
  + bootstrap"; afterwards ESPHome OTA works normally.
- Needed a **custom board JSON**: the Quectel bootloader stages OTA at
  `0x132000`, not Tuya's `0x12A000`. It also needed
  `bkcrypt_coeffs: 00000000…` (no flash encryption key on the FC41D).
  - **We don't need that JSON.** LibreTiny ≥ 1.13 (PR #379) ships
    `generic-bk7231n-qfn32`, whose download partition is at `0x132000`.
  - It has no Tuya crypt coefficients, and LibreTiny 1.14 adds a
    `ble_bonding` partition.
  - Rippleon's own JSON (`0x132000+0xAE000`) overlaps its calibration/kvs
    area, so don't copy it.
  - Check the layout against our own dump anyway.
- Sniffed MCU↔module AT traffic at boot to learn which commands the MCU sends.
- Wrote two external components:
  - `rippleon_at` emulates the AT firmware: it accepts `AT+QBLE…` setup,
    turns `AT+QBLEGATTSNTFY` into "notifications" consumed locally, and injects
    "GATT writes" as raw bytes.
  - `rippleon_charger` speaks the charger's app protocol over that virtual BLE
    pipe and exposes entities.
- Build flag `-DLT_SERIAL_BUFFER_SIZE=8192`, because `uart.rx_buffer_size` is
  ignored on bk72xx; the default is 256. (marsmod receives the MCU's UART
  into its own buffer instead: LibreTiny's serial buffer loses count under
  load, see `components/hame_at/rx_ring.h`. That may also explain the
  "dropped" bytes below.)
  - Their `PLAN.md` also reports the BK RX FIFO **dropping 16–32 leading bytes
    of long AT lines under load**.
  - Logging big bodies at 115200 overflowed the UART.
  - So `hame_at` must re-sync on line starts and keep logging off the hot path.
- Kept two 2 MiB flash dumps for restore; they did not redistribute stock
  firmware.

### 2.1 Other prior art to build on

- **[lucavb/prometheus-marstek-mqtt-exporter](https://github.com/lucavb/prometheus-marstek-mqtt-exporter)**
  (MIT, Go). It reverse engineered the **HMJ-2 / B2500-D** firmware from the
  MCU side. Relevant findings:
  - **MCU:** `docs/firmware.md` says the MCU drives a Quectel FC41D "entirely
    by AT commands" and runs no TCP/IP stack of its own. Its AT list matches
    §4 (86 distinct `AT+` strings).
    - It identifies the HMJ MCU as **STM32F1/GD32F103-class** (raw 0x29000-byte
      image), whereas our photos show an **N32G452** (probably HMB/HMA).
    - So the MCU may differ per generation. That doesn't matter here, since we
      only replace the module, but the board layout and flashing access
      probably differ too.
  - **LAN CT meter:** the MCU speaks **Shelly Gen2 JSON-RPC**
    (`EM.GetStatus`, `EM1.GetStatus`) over an `AT+QIOPEN` TCP socket. This
    confirms the socket passthrough in §4 is mandatory.
  - **Cloud HTTP:**
    - `setB2500Report` sends a burst every ~15 s for ~8 min after boot, then
      runs about every 10 min.
    - Its `v=` parameter is AES-128-ECB with a fixed key.
    - `getDateInfo` runs once per boot, and `puterrinfo` is event-driven.
    - The repo ships a Go **cloud emulator** (`emulator/`). It is a ready
      reference for the "answer locally" HTTP handlers in §4.
  - **MQTT:** `docs/mqtt.md` has a field table for the `cd=1` reply.
    - Several meanings conflict with the exporter's own labels, so treat them
      as unverified.
    - `cd=221` (settings snapshot), `cd=206` (calibration) and `cd=222` (CT
      state) also exist.
    - hm2mqtt's definitions remain our reference.
  - **MCU OTA over BLE** (`ff06`) is protected only by a byte-sum. So any BLE
    client in range can reflash the MCU today. Our firmware should **not**
    pipe arbitrary `ff06` writes through without an explicit opt-in. The only
    `ff06` use in esphome-b2500 is the fixed "hardware reset" frame.
  - **BMS:** `docs/bms-protocol.md` covers MCU↔BMS I²C. It concludes per-cell
    voltages aren't exposed in software, but esphome-b2500's cell-info command
    (`0x0F`) does return them on v1/v2, so that conclusion is HMJ-specific or
    wrong. Check it in Phase 0.
- **AstraMeter `docs/marstek-mqtt-http.md`** is the CT002/CT003 side of the same
  cloud: MQTT bring-up over AT, topic layout, and the `getDateInfo` reply
  format `_YYYY_MM_DD_hh_mm_ss_…`.
- **hame-relay `docs/device-matrix.md`**: which broker, topic prefix and
  topic-id encryption each device/firmware uses. This is needed only for the
  optional cloud mode.
- **hm2mqtt** decodes the `cd=` payloads and builds commands for every device
  type.
- **esphome-b2500** has the BLE app-protocol codec and entities (§5.2).

## 3. B2500 hardware facts we already have

- **MCU:** N32G452, Cortex-M4F, 256 KB flash. Datasheets are in `doc/nation/`.
- **Wi-Fi/BLE:** Quectel FC41D. The AT manual (EN/CN), the TE-B user guide and
  the AWS IoT guide are in `doc/quectel/`. The `tools/fc41d/` folder already
  contains `bk7231flasher_1.1.6.zip`.
- **BMS AFE:** SinoWealth SH367309 (`doc/sinowealth/`).
- **Board headers** (from `pics/`):
  - An MCU **SWD header**: `P-`, `NRST`, `M-VCC`, `SWDIO`, `SWCLK`, `P-`
    (`pics/20231218_154300.jpg`).
  - A **UART header**: `P-`, `U1RX`, `U1TX`, `M-VCC`
    (`pics/20231218_154145.jpg`).
  - `P-` is pack negative, i.e. ground for logic but **not earth**; see §9.
- **Hame's "update tool"** (`pics/20240106_*.jpg`, `vids/`) is a USB-UART board
  with `BOOT/TX/RX/VCC/GND`.
  - So the N32G452 can also be serviced over its UART bootloader.
  - Not needed for this project, but **NRST on the SWD header lets us hold the
    MCU in reset**. That keeps its TX line quiet while we flash the FC41D on
    the shared UART.
- **FC41D daughterboard.** The
  [noone2k hm2500pub teardown](https://github.com/noone2k/hm2500pub/wiki/Teardown)
  (V2 unit) shows the FC41D on a small board marked **`B2500-FC41D-MK-V1.1`**:
  - it has its own buck converter, and pin headers into the main board;
  - an unpopulated ~6-pad row on its edge may be a programming header (a
    guess);
  - V1 units use an external antenna on a pigtail that tears easily when the
    top is lifted.

  If the board unplugs, we can **flash it on the bench**, with no MCU on the
  bus and no 51 V pack in reach.
- **Module firmware is a Hame build of Quectel's AT firmware.** From
  [sphings79/Marstek-Venus-Firmware-Reverse-Engineering](https://github.com/sphings79/Marstek-Venus-Firmware-Reverse-Engineering),
  `HM_HIE_FC41D/`:
  - The builds are `FC41DAAR18A04M02_HM` (202409090159) and
    `FC41DAAR18A05M02_HM` (202512040647).
  - Hame added `AT+HMIOPEN` (a TCP tunnel) and a "connect_key". It also added
    default station credentials **`hellow` / `12345678`**. Those exact strings
    are in every B2500 MCU image, so the MCU probably treats them as
    "not provisioned". **The emulator must never report that SSID.**
  - The B2500 MCU images don't use `AT+HMIOPEN` or `AT+QFOTA`.
  - B2500s are reported on module version 202409090159
    ([akkudoktor wiki](https://akkudoktor.net/t/wiki-marstek-b2500-bkw-speicher-infosammlung/37734)).
- **Unknown, to be determined in Phase 0:**
  - Whether the daughterboard unplugs. Failing that, whether pads 19/20 (MAIN
    UART), 9 (CEN) and 25/26 (debug UART) are reachable without desoldering.
  - Whether `U1RX/U1TX` is the MCU↔FC41D link or a separate service port.
  - The UART baud rate (115200 expected; `AT+QSETBAND` is never sent by the
    MCU).

## 4. What the MCU expects from the module

Extracted with `strings` from `HMA-1/V255`, `HMB-1/V144`, `HMJ-2/V118`,
`HMG-50/V154`. The manual for every command except `QBLETRANMODE` is in
`doc/quectel/en_Quectel_FC41D_AT命令手册…pdf`.

| Group | Commands the MCU sends | What the emulator does |
|---|---|---|
| System | `AT+QRST`, `AT+QVERSION`, `AT+QWLANOTA=<url>` | `QRST` triggers a fake reboot banner. `QVERSION` returns the stock version string, captured in Phase 0; it is reported to the cloud as `fcv`/`fc4_v`. **`QWLANOTA` is answered with `ERROR` and never executed**, so the cloud can't overwrite ESPHome. |
| Wi-Fi | `AT+QSTAAPINFODEF=<ssid>,<pwd>`, `AT+QSTAST`, `AT+QGETWIFISTATE` (expects `ssid=…`, `rssi=…`), `AT+QGETIP=station` | ESPHome's `wifi:` owns the radio. Reply `OK` to credential writes, optionally logging them. Report the real state, SSID, RSSI and IP. Emit `+QSTASTAT` URCs on connect/disconnect. |
| BLE | `AT+QBLEINIT=2`, `AT+QBLEADDR?`, `AT+QBLENAME=<type>_<4 hex>`, `AT+QBLEGATTSSRV=FF00`, `AT+QBLEGATTSCHAR=ff01/ff02/ff06`, `AT+QBLEADVPARAM`, `AT+QBLEADVSTART`, **`AT+QBLETRANMODE=ff02`** (not in the manual), `AT+QBLEGATTSNTFY=ff02,<len>,<hex>` | This becomes a **virtual BLE pipe**; see §5.2. `QBLEADDR?` **must return the stock BLE MAC**: the MCU derives the device id used in topics, the BLE name and the cloud identity from it. |
| MQTT | `AT+QMTCFG` (version/keepalive/ssl/datatype), `AT+QMTOPEN=0,"host",port`, `AT+QMTCONN=0,"id"[,"user","pwd"]`, `AT+QMTSUB=0,1,"hame_energy/<type>/App/<id>/ctrl",0`, `AT+QMTPUB=0,0,0,0,"hame_energy/<type>/device/<id>/ctrl",len,"<payload>"`, `AT+QMTCLOSE` | **Terminate locally by default.** Ack open/conn/sub. Capture every `QMTPUB` payload (the `cd=` key=value protocol hm2mqtt already decodes). Inject commands as `+QMTRECV: 0,0,"…/App/…/ctrl",<len>,"cd=…"`. Optionally forward to the user's broker or the Hame cloud; see §5.3. |
| TLS | `AT+QSSLCERT="CA"/"User Cert"/"User Key",2,<len>` + raw bytes, `AT+QSSLCERT?`, `AT+QSSLCFG` | Accept and store (or discard) the PEMs. They are only needed for optional cloud passthrough. |
| HTTP | `AT+QHTTPCFG="url"/"sslctxid"`, `AT+QHTTPGET=60`, `AT+QHTTPPOST=<len>,120,120`, `AT+QHTTPREAD=60` | **Time sync comes from here.** `getDateInfo<region>.php` answers `_YYYY_MM_DD_hh_mm_ss_…` (see AstraMeter `docs/marstek-mqtt-http.md` §6.3). Answer it **locally from SNTP**, and answer `put_tenmins_v2` / `puterrinfo` locally with an empty 200. **Pass every other URL through to the real network**, which keeps MCU OTA working (§5.5); Venus also polls local P1 meters over plain HTTP (`/api/v1/data`, `/v1/json`). |
| Sockets | `AT+QIOPEN=1,"UDP SERVICE",…` / `"TCP"`, `AT+QISEND`, `AT+QIRD`, `AT+QICLOSE` | **Real passthrough** via lwIP sockets. This is how v2/v3/Venus talk to CT meters and local energy meters; it must keep working. Emit `+QIURC: "recv",…` and `"closed"`. |

The manual's URC section (§3) defines the formats the MCU parses: `+QMTRECV`,
`+QMTSTAT`, `+QBLESTAT`, `+QSTASTAT`, `+QIURC`, `+QHTTPGET`. The current online
manual
([developer.quectel.com](https://developer.quectel.com/doc/shortrange/FC41D/en/Resources/AT-Firmware/AT-Commands-Manual.html))
documents `AT+QBLETRANMODE=<uuid>[,<state>]`:

- While a central is connected, **UART bytes from the MCU go out as
  notifications on that UUID**, and peer writes appear raw on the UART.
- The mode ends on disconnect; `state=1` re-enters it on the next connection.
- `+++` exits it.

So the emulator has a **second UART mode**. While a "BLE session" is open, the
UART carries raw data, not AT lines. The B2500 MCU also uses explicit
`AT+QBLEGATTSNTFY`; which one it uses when must come from captures.

Real firmware also deviates from the manual in places:

- `+QSTASTAT:` sometimes has a space and sometimes not.
- `+QBLEMTU:<517>` prints literal angle brackets.
- Rippleon's MCU published with a `>` prompt + Ctrl-Z, not the inline
  `QMTPUB` form.

Captures win over the manual.

**The authoritative list is what a real module sends**, including any quirks of
the Hame-specific build. (`QBLETRANMODE` turned out not to be Hame-specific:
Quectel's generic build `FC41DAAR03A09M02` has it too, see §4.1.) Phase 0
captures it.

### 4.1 Captured from a stock module (FC41D-TE-B, 2026-11-04)

`esphome-b2500/tools/fc41d_probe.py` against the eval kit's module. It runs
Quectel's **generic** build `FC41DAAR03A09M02.bin_202406260343`, not Hame's
`FC41DAAR18A04M02_HM`, so this is close to, not identical with, what a
battery's module sends. A flash dump of that module (2 MB, kept privately: the
config sector at 0x1E0000 holds its MAC and RF calibration) confirms the
build: "build at Jun 26 2024 03:42:58", app image up to 0x118000 (32 data +
2 CRC bytes per 34-byte block), OTA area empty, no Hame or Marstek strings.


**Hame's build** is in sphings79/marstek-firmware-archiv
(`firmwares/VNSD-0/FC41D/202409090159/…_HM_HIE_FC41D_remote_ota.rbl`, the
file `AT+QWLANOTA` downloads): an RT-Thread RBL package, algo 0x102 =
AES-256-CBC with Beken's default key/IV (`0123456789ABCDEF0123456789ABCDEF`
/ `0123456789ABCDEF`) over gzip, version `FC41DAAR18A04M02_HMV02`, built
"Sep 9 2024 01:59:17", 1,015,440-byte app. It is the generic Quectel
firmware plus Hame extensions: `AT+HMIOPEN` (a TCP link to Hame,
"hame_tcp"), `AT+QBLESEND`, `AT+QWDG` (module watchdog), `AT+QGMR`,
`AT+QSETBAUD`, `+QFOTASTA:` URCs during OTA, and a `QBLEGATTSCHAR` query.
None of the MCU images in `firmware/downloads` uses those. **Every `+Q`
format string is the same as in the generic build except one:** push-mode
socket data is `%s+QIURC: "recv",%d,%d,"%s",%d%s` (generic: a comma after
the port). Responses (`OK`/`ERROR`) are built in code shared by both, so the
Hame build almost certainly answers with a bare `OK\r\n` too; the emulators
keep the CRLF-framed responses anyway (see the race below), which every MCU
image parses.

- **Framing.** Responses have no leading CRLF: `OK\r\n`,
  `+QVERSION:…\r\nOK\r\n`. Unsolicited output does: `\r\nready\r\n`,
  `\r\n+QHTTPGET: 0,200\r\n`, `\r\n+QMTOPEN: 0,-1\r\n`, `\r\n+QIOPEN: 1,0\r\n`,
  `\r\n+QIURC: …`, `\r\nCONNECT\r\n`. Exception: `+QSTASTAT:…\r\n` has none.
  `+++` is answered with a bare `OK\r\n`.
- **The emulators keep `\r\n<text>\r\n` for responses for now.** The HMA V232
  image in `marstek_emu`, with the module model switched to the stock
  framing, loses the first `+QHTTPGET` result when its CT task sends a
  `QISEND` in between, and retries the time request 30 s later. The MCU's
  `send_at` (0x0800E8D8) is non-blocking and shares one "OK seen" flag
  (0x20007DA3) between tasks. With CRLF-framed responses the same moment
  goes through. A capture from a battery's own module settles which one the
  Hame build uses.
- **System.** `ATE0`/`ATE1` → `ERROR`; unknown commands → `ERROR`;
  `AT+QECHO=0` → `OK`. `ready` ~1.1 s after reset (after two glitch bytes
  `ff 00`). `+QVERSION:` and `+QWLMAC:` without a space; MACs lower case.
  `QBLEADDR` is the Wi-Fi MAC with different last two bytes
  (`aa:bb:cc:00:11:22` / `aa:bb:cc:00:11:23`), so it cannot be derived:
  copy it from the stock module.
- **TLS.** `QSSLCERT?` with nothing stored: three lines
  `+QSSLCERT: "CA",0` … without a checksum (build 202406260343 lies between
  the two builds known to send none).
- **Wi-Fi.** `QSTAAPINFO` → `OK` after 145 ms, `WLAN_CONNECTED` 3.2 s later,
  `GOT_IP` 100 ms after that. `QGETWIFISTATE` is key=value in the generic
  build too: `+QGETWIFISTATE:ssid=x,bssid=44:4e:…,rssi=-79,channel=1,cipher_type=CCMP`;
  `ERROR` while down. `QGETIP` while down: all fields `0.0.0.0` and `OK`.
- **HTTP.** `+QHTTPGET: 0,200` (no length) 90 ms after `OK` on a fast network.
  `QHTTPREAD`: `\r\nCONNECT\r\n<body>OK\r\n\r\n+QHTTPREAD: 0\r\n`; the body
  runs straight into `OK`. The real getDateInfo answer is
  `_2026_11_04_16_54_28_04_0_0_0`, the format answered locally.
- **MQTT.** `QMTOPEN` to an unreachable broker: `OK`, then `+QMTOPEN: 0,-1`
  after 30 s; `QMTCONN`/`SUB`/`PUB`/`DISC`/`CLOSE` without a session →
  `ERROR`. Against a LAN broker: `+QMTOPEN: 0,0` 70 ms after `OK`,
  `+QMTCONN: 0,0,0` 25 ms, `+QMTSUB: 0,1,0,0` 40 ms, `+QMTPUB: 0,0,0` 20 ms,
  then the broker's echo of the client's own publish as
  `+QMTRECV: 0,0,"topic",15,"payload"` (message id 0 for QoS 0).
  `QMTDISC` → `OK`, `+QMTDISC: 0,0`; a `QMTCLOSE` after it → `ERROR`.
- **UDP SERVICE.** `+QIOPEN: 1,0` 20 ms after `OK`; `+QIURC: "recv",1`;
  `QIRD=1,0` → `+QIRD: 5,0,5`; `QIRD=1,1500` names the sender:
  `+QIRD: 5,"192.168.1.96",51494\r\nhello\r\nOK`; `QICLOSE` → `OK` then
  `\r\n+QIURC: "closed",1`. Push mode (access mode 1, as the B2500 opens it):
  `\r\n+QIURC: "recv",1,5,"192.168.1.96",59208,\r\nhello\r\n` (comma after
  the port). `QISEND=1,4,"pong","<ip>",<port>` → `+QISEND: 4\r\nOK`; the
  prompt form with a destination (`QISEND=1,5,"<ip>",<port>`) → `ERROR`.
  `QISTATE?` → `+QISTATE: 1,"UDP SERVICE","<own ip>",0,12345,2`.
- **BLE.** `QBLESTAT` → `NOINIT` / `ADVERTISING` / `CONNECTED` /
  `DISCONNECTED`; `QBLEADVSTART` takes 150–380 ms. A phone connecting:
  `+QBLESTAT:CONNECTED\r\n`, then `+QBLEMTU:<512>\r\n` 65 ms later (no
  leading CRLF on either, brackets literal). `QBLEGATTSCHAR` makes every
  characteristic **write + notify** (no read, no write-without-response).
  With the probe as the central (bleak, `--ble`):
  - **Phone writes reach the UART as raw bytes, no URC**, ~45 ms later, in
    AT mode and in transparent mode alike, for ff01 and ff06. Even the CCCD
    write that enables notifications arrives as `01 00`.
  - `QBLEGATTSNTFY=ff02,6,<12 hex>` sends 6 binary bytes; without a length
    the argument goes out as text (`10_24_25_…`); a length with raw bytes
    (`ff02,3,abc`) → `ERROR`.
  - In transparent mode every UART chunk goes out as one notification on
    ff02 (`AT\r\n` included); `+++` → `OK` returns to AT mode and keeps the
    connection.
  - While connected, `QBLESTAT` answers `+QBLESTAT:CONNECTED` and the `OK`
    only ~400 ms later. `QBLEGATTSNTFY` without a connected central → `ERROR`.
  **`QBLETRANMODE=ff02` enters transparent mode at once, connected or not:**
  no AT answers until `+++` (answered `OK`). The B2500 image sends it only
  from its BLE bulk-transfer state machine (0x0800EEDC: progress frame
  `73 06 23 01 02 55` every second, `73 06 23 01 03 54` on failure, `+++`
  after 30 s without data), never during normal operation. It needs the mode
  only for the MCU→phone direction: phone writes reach the MCU raw anyway.

## 5. Proposed firmware architecture

```
                N32G452 (stock)                    FC41D / BK7231N running ESPHome
           ┌──────────────────────┐  UART   ┌──────────────────────────────────────────┐
           │ BMS, inverter, MPPT  │◀──────▶│ hame_at  (AT command emulator)           │
           │ Hame app protocol    │  AT     │   ├─ wifi shim  → ESPHome wifi           │
           └──────────────────────┘         │   ├─ ble pipe   → b2500 protocol (§5.2)  │
                                            │   ├─ mqtt term. → cd= protocol  (§5.3)   │
                                            │   ├─ http       → local answers / proxy  │
                                            │   └─ sockets    → lwIP passthrough       │
                                            │ b2500 (existing esphome-b2500 codec)     │
                                            │ ESPHome API / web_server / OTA / SNTP    │
                                            └──────────────────────────────────────────┘
```

### 5.1 `hame_at`: the AT emulator (new, device-agnostic)

- A line-oriented parser on a `uart:` bus. It handles the "length then raw
  bytes" modes (`QSSLCERT`, `QHTTPPOST`, `QISEND`) and keeps a strict
  one-command-at-a-time `OK`/`ERROR` discipline.
- Handlers are registered per command family, so device components plug in
  without editing the core.
- **A transcript logger is a first-class feature** (`logger` level
  `VERY_VERBOSE` per direction). It is how we debug unknown commands in the
  field; unknown commands answer `OK` and are logged loudly.
- **Plain C++ with no ESPHome dependency in the parser**, so it can be
  host-tested against captured transcripts, the same way
  `esphome-b2500/tests/codec_tests` already compiles the codec with `g++`.

### 5.2 BLE pipe: reuse esphome-b2500 as-is (the shortest path to entities)

- The MCU publishes app-protocol notifications as
  `AT+QBLEGATTSNTFY=ff02,<len>,<hex>`, as `73 len 23 cmd … xor` frames and as
  the `soc_t1_t2_cell…` ASCII cell frame.
- After `QBLETRANMODE=ff02`, "GATT writes to ff01" are delivered to the MCU as
  **raw bytes** on the UART.
- So we can drive the MCU exactly like a phone does, without a radio.

`esphome-b2500` already has a transport-free protocol layer: `b2500_codec.*`
(framing, parsers, encoders) and `b2500_state.*` (dispatch, firmware gating,
setters). All the ESP32/BLE coupling sits in `b2500_base.*` and `__init__.py`.

**Refactor:**

- Split `B2500ComponentBase` into a transport-agnostic hub with a pure-virtual
  `send_command(vector<uint8_t>)`, `send_raw_ff06(...)` and `is_connected()`.
- Add two transports: the existing `ble_client` one, and a new `hame_at` one.
- The poll queue, actions and every entity platform stay the same.
- Entities parented to `B2500ComponentBase/V1/V2` (number/switch/select/button/
  datetime) need their `Parented<>` type loosened to the hub.
- The ESP32 build must stay byte-for-byte compatible; CI already builds every
  example.

This gives v1 and v2 (HMB/HMA/HMK/HMF/HMJ) their full existing entity set on
day one, including cell voltages, which the MQTT protocol doesn't carry.

### 5.3 MQTT: local termination, with optional cloud forwarding

The MCU's MQTT session always ends on the module, so the MCU is always
"connected" and local polling and control never depend on the internet.
Beside that, two independent, switchable outputs:

1. **Local (always on).** Inject `cd=1` polls and commands via `+QMTRECV` on
   the topic the MCU subscribed to. Capture every `QMTPUB` and decode it into
   entities.
   - Port the B2500 parts of hm2mqtt's device definitions to C++: about
     3,200 lines of TypeScript across `b2500Base/V1/V2.ts` and
     `cellBalancingMessage.ts`. Share hm2mqtt's test payloads as fixtures.
   - The BLE channel (§5.2) gives entities before that port exists.
2. **Cloud forwarding (`cloud: true` by default, also a runtime switch).** Open a real
   MQTT session to the Hame cloud with exactly what the MCU sent: host/port
   (`QMTOPEN`), client id/user/password (`QMTCONN`), TLS settings (`QMTCFG
   "ssl"`, `QSSLCFG`), and CA/client cert/key (`QSSLCERT` uploads). Then:
   - MCU publishes go upstream verbatim;
   - cloud messages on the MCU's subscriptions are delivered to the MCU;
   - local polls and commands are merged in.

   The Marstek app keeps working remotely.
   - **On by default (decided 2026-11-01):** a flashed unit behaves like a
     stock one towards the cloud and the app. Users who want no cloud traffic
     set `cloud: false` or turn off the switch.
   - **Topics, broker choice and topic-id encryption are the MCU's.** We
     forward them unchanged, so none of hame-relay's device matrix is needed
     on the module.
   - **The cloud link has its own reconnect loop and never touches the MCU's
     session state.** A cloud outage doesn't disturb local control.
   - **HTTP follows the same switch**, per kind of traffic (see "Cloud access
     levels" below).
   - **Certificates.** The MCU asks `AT+QSSLCERT?` before uploading. Answer
     "none stored" so it uploads on every boot, and keep the PEMs in RAM
     only. They are never logged and never exposed through the API.
   - **TLS on the BK7231N.** ESPHome's `mqtt:` TLS is ESP32-only, so this
     needs a small MQTT 3.1.1 client (QoS 0/1 publish, subscribe, ping) on
     LibreTiny's `MbedTLSClient` (BDK mbedTLS). The stock module does exactly
     this on the same chip and SDK, so it's feasible.
   - **The cost is RAM:** an RSA client-cert handshake peaks at tens of KB.
     Measure it on the eval kit together with BLE.
   - **MCU firmware updates** arrive through the cloud (§5.5). With cloud on,
     an app-triggered MCU OTA would pass through. Keep an `allow_mcu_ota`
     option (default off) that answers the OTA download locally with an
     error.
3. **Own broker (`broker:`, optional).** Republish the MCU's raw payloads on
   the same topics to a local broker, so existing hm2mqtt setups keep working
   during migration.

**Cloud access levels (decided 2026-11-03, built in esphome-b2500 `e6d65f4`).**
The user chooses how much cloud the module emulates (Marsrelay-style) and
how much it passes through.

- **Master switch.** `cloud:` (also a switch in Home Assistant). Off: the
  module answers everything itself.
- **Per kind of traffic.** While cloud access is on, `cloud_access:` sets a
  mode for each kind:
  - `mqtt`: `forward` or `local`. In `local` the module also echoes the MCU's
    publishes to its own matching subscriptions, as a broker would; Venus
    needs this.
  - `time` (`getDateInfo`): `forward`, `local` or `auto`.
  - `device_config` (getDeviceFire limits, SOC, schedules, weather):
    `forward`, `local` or `auto`.
  - `reports` (statistics and error uploads): `forward`, `local` or `auto`.
- **`auto`** passes through and answers locally when the cloud fails.
- **Defaults:** `forward` / `auto` / `auto` / `forward`.
- **Not covered by these modes:** LAN requests (meters) always go out, and
  MCU firmware downloads stay behind `allow_mcu_ota`.

### 5.4 Wi-Fi, time, identity

- **Wi-Fi:** ESPHome `wifi:` plus the captive-portal fallback AP. Credentials
  pushed by the app via BLE (cmd `0x05` → `QSTAAPINFODEF`) are ignored by
  default. Optionally, honour them via `wifi.configure`.
- **Time:** SNTP in ESPHome, served to the MCU through the faked
  `getDateInfo` reply. Keep esphome-b2500's daily `set_datetime` (cmd `0x14`)
  as well.
- **Identity:**
  - `QBLEADDR?` returns `ble_mac` from YAML. Its default is read from the
    chip; it must be verified to equal the stock module's BLE MAC during
    Phase 0.
  - `QVERSION` returns `module_version`, defaulting to the stock string.
  - Getting these wrong changes the device id the MCU puts in topics and the
    app binding.

### 5.5 OTA

- **Module (ESPHome):** the normal ESPHome OTA once flashed. `QWLANOTA` from
  the MCU is refused.
- **MCU:** stock MCU OTA works because the MCU fetches the image itself
  through `QHTTPGET/QHTTPREAD` (cf. `firmware/mitm_flow.py`, `otaSelfBoot`).
  - With HTTP passthrough, the app/cloud-triggered path keeps working while a
    cloud channel exists.
  - Later, an ESPHome action could trigger an MCU update from a local URL,
    using images from `firmware/downloads/`. **Gate it behind an explicit
    "I know what I'm doing" option**; bricking the MCU is far worse than
    bricking the module.

### 5.6 Keeping phone-app BLE

**ESPHome has BLE on BK72xx, but only as a central/scanner.** Since 2026.8 it
ships `bk72xx_ble` (the controller, esphome PR #17775) and
`bk72xx_ble_tracker` (a scanner).

- It needs beken-bdk **3.0.78**; 3.0.33 can crash at boot with BLE compiled
  in.
- esphome PR #21531 (on `dev` since 2026-10-26) moves bk72xx to LibreTiny
  1.14 with BDK 3.0.78 by default. LibreTiny 1.14's own `platform.json` still
  pins 3.0.33.
- While BLE is active, Wi-Fi power-save is forced to `none`.
- **There is no GATT server/peripheral component, in ESPHome or in
  OpenBeken** (OpenBeken only has a scan-only BT proxy).

**The GATT server API is already in the SDK and linked.** Checked against
libretiny `c81bc9c` (v1.14.0) and framework-beken-bdk:

- `cores/beken-7231n/base/config/sys_config.h` sets `CFG_SUPPORT_BLE 1`.
- `builder/family/beken-72xx.py` compiles the BDK's BLE 5.1 host/profile
  sources (`driver/ble/ble_5_1/…`). It links `libble_bk7231n.a` and defines
  `WIFI_BLE_COEXIST`.
- The BDK's `ble_pub/ui/ble_ui.h` and `ble_pub/app` expose a GATT **server** API:
  - `bk_ble_create_db()`: a custom service and characteristics, so we can
    build `FF00` with `ff01`/`ff02`/`ff06`;
  - `bk_ble_create_advertising()`, `bk_ble_set_adv_data()`,
    `bk_ble_start_advertising()`;
  - `bk_ble_send_ntf_value()`: notifications;
  - `ble_set_notice_cb()`: write, connect and disconnect events.
- What's missing:
  - Bare LibreTiny doesn't start the BLE task; it excludes
    `ble_pub/app/src/app_ble_task.c`. ESPHome's `bk72xx_ble` now takes care
    of that.
  - A **GATT server** wrapper.

So BLE is a custom-component job, not a dead end: a `bk72xx_ble_server`
built on top of `bk72xx_ble`. It adds the service DB, advertising and the
notify/write callbacks, and maps the `AT+QBLE*` commands from §4 onto it.
It would also be a good upstream contribution to ESPHome.
The MCU's own BLE setup sequence (init, name, `FF00`, three characteristics,
adv params, adv start) maps nearly 1:1 to those calls. Then:

- notifications from the MCU (`QBLEGATTSNTFY`) go out over the air to the
  phone **and** into the local b2500 parser;
- phone writes on `ff01` go to the MCU as raw bytes, exactly as the stock
  module does after `QBLETRANMODE`;
- the Marstek app keeps working locally over Bluetooth.

Unknowns to settle in a spike (Phase 2a):

- **Concurrent use:** does Wi-Fi+BLE coexistence hold up under ESPHome load?
  The stock Quectel firmware proves the silicon can do it.
- **RAM:** is there headroom with ESPHome, the API and the BLE stack together?
- **Link-time conflicts:** does the BLE task conflict with anything LibreTiny
  fixes up at link time? That's presumably why `app_ble_task.c` is excluded.
- **Arbitration:** the phone and the local poller share one MCU request
  channel, so the hub must arbitrate (one request in flight; route each
  notification to whoever asked, or to both).

If the spike fails, there are hardware fallbacks, in order of preference:

1. **UART man-in-the-middle:** leave the FC41D stock and splice an ESP32-C3
   into the MCU↔FC41D UART. It passes AT traffic through and injects
   `cd=`/BLE-pipe commands of its own.
   - Everything stock is kept: BLE, cloud and the app.
   - The cost is cutting two traces and finding 3.3 V budget for a second
     radio.
2. **Replace the FC41D with an ESP32-C3 module** running the same `hame_at`
   component plus ESPHome's `esp32_ble_server`. This means desoldering an LCC
   module; only for the brave.

What we lose regardless:

- **Factory Wi-Fi provisioning via the app.** It's replaced by ESPHome's
  captive portal / improv-serial. Alternatively, honour `QSTAAPINFODEF`
  if BLE works.
- **Possibly warranty.**

## 6. Phased plan

Every phase has an exit criterion; don't start the next one before it is met.

**Our units:** 2 × HMA (v2), 1 × HMB (v1), 1 × HMJ (v3, B2500-D).

The AT surface differs per generation. This comes from latest-image `strings`
(`HMA-1/V255.2`, `HMB-1/V144.1`, `HMJ-2/V118`):

| | HMB (v1) | HMA (v2) | HMJ (v3) |
|---|---|---|---|
| BLE (`QBLE*`, incl. `QBLETRANMODE`), Wi-Fi, `QVERSION`, `QRST`, `QWLANOTA` | ✔ | ✔ | ✔ |
| MQTT + `QSSLCERT`/`QSSLCFG` | ✔ (`hame_energy/` only) | ✔ (`hame_energy/` only) | ✔ (**both** `hame_energy/` and `marstek_energy/`) |
| HTTP (`QHTTP*`) | ✔ | ✔ | ✔ (+ `setB2500Report`, local `http://%s/v1/json`) |
| Sockets (`QIOPEN`/`QISEND`/`QIRD`/`QICLOSE`), `QGETIP` | — | ✔ (one UDP service + one TCP) | ✔ (UDP service + **two** TCP sockets, `QISTATE?`) |
| LAN meter | — | CT via UDP | CT via UDP + **Shelly Pro 3EM / EM gen3 / Pro EM50 JSON-RPC** over TCP |
| esphome-b2500 support | `generation: 1` | `generation: 2` | `generation: 2` with HMJ gating |

**What this means for the order of work:**

- **HMB is the smallest surface**: no sockets at all. It is a good second
  target once HMA works.
- **HMJ is the largest and the most different.** It may have a different MCU
  and board (§2.1), so do its Phase 0 recon early, before assuming the
  daughterboard flashing path applies to it.

**Unit roles:**

- **HMA #1: lab unit.** Flashed first. If its daughterboard unplugs, its module
  is also the bench dev board.
- **HMA #2: stock reference.** The same generation, so it gives a true A/B
  comparison during the soak. It stays stock until the lab unit has run a week.
- **HMB: second target.** Its smaller AT surface makes it a quick win after
  HMA. There's no like-for-like reference, so rely on the restore dump.
- **HMJ: last.** Recon early, flash last.

**Phase −1: inventory without opening anything.**

- Read each unit's device type, MCU firmware version and module firmware
  version over BLE:
  - esphome-b2500 (`FC41D_INFO`, cmd `0x23`), or
  - <https://tomquist.github.io/hmjs/>.
- The BLE name (`<type>_xxxx`) in any BLE scanner already confirms the device
  type, e.g. whether the second HMA really is an HMA.
- The module version tells us which units still run Hame module firmware
  **202409** (relevant for Phase 5). Don't update the module firmware of any
  unit until then.

**Test hardware: B2500 units only.** No Venus, Jupiter or spare BK7231N dev
board. Several units make that workable:

- **Lab unit.** One B2500 is the lab unit. Its FC41D gets flashed first.
  If the daughterboard unplugs, that module doubles as the "dev board" on the
  bench (3.3 V supply plus USB-UART), with no pack attached.
- **Reference units.** The other units stay stock. They are the source of
  captures, the side-by-side comparison in Phase 3, and a known-good module if
  the lab unit's ever needs swapping.
- **Recommended purchase: the Quectel FC41D-TE-B evaluation board**
  (DigiKey part `FC41DAGTB`, about €35 incl. VAT).
  - It carries the same module as the B2500s, with no soldering.
  - It has USB-UART bridges on both the main UART (J201: AT and flashing) and
    the debug UART (J202).
  - Its reset button (SW301) drives CEN, so `ltchiptool` works over USB:
    press reset when the tool waits for the link.
  - It runs the BLE spike and the Phase 2 bench work without risking a B2500
    module. Its J602 header exposes the module-side UART pins, so a USB-UART
    "MCU simulator" connects with jumper wires.
  - Back up its generic Quectel AT firmware first: it is a vanilla reference
    to compare against the Hame build.
- **Generations.** Each needs its own captures. HMK/HMF and the other v2
  variants aren't on hand, so they're out of scope until someone with one
  shows up.

### Phase 0: Recon on a real unit (no writes)

1. Open a unit and photograph both sides of the main board. Locate the FC41D,
   CEN, pads 19/20 and 25/26. Map `U1RX/U1TX` with a continuity tester (MCU
   pin? FC41D pin?).
2. **Logic-analyser capture of MCU↔FC41D** (both directions, decoded as UART):
   - cold boot;
   - Wi-Fi join;
   - cloud MQTT connect;
   - the app over BLE (read and set every setting the app offers);
   - the app over cloud;
   - an MCU OTA;
   - a Wi-Fi loss.

   Do this for one unit of each generation you own. Store the captures in
   `dumps/at/`.
3. Read out the FC41D flash with `ltchiptool flash read bk7231n`:
   - **Off-board if the daughterboard unplugs.** Otherwise in-circuit **with
     the MCU held in reset via NRST**. Rippleon suspects that holding CEN low
     while their MCU ran caused a torn write to the MCU's stored serial.
   - Read it twice and compare.
   - Read the flash ID: FC41D comes in 2 MB and 4 MB variants.
   - Read the eFuse via "chip info" to confirm there is no crypt key.
   - No public Marstek FC41D dumps exist; this dump is the only restore path.
     **Dump every unit you own, labelled by serial**: the MAC and RF
     calibration are per unit, so one unit's dump is not a restore image for
     another.
   - From each dump, extract the Quectel version string, the BLE/Wi-Fi MAC and
     the RF calibration/TLV area. Check the partition table against LibreTiny's
     `generic-bk7231n-qfn32` (`0x132000` OTA area).

**Exit:** annotated transcripts covering every command in §4; a verified stock
dump that we have **written back successfully at least once** (proves the
flashing path and the restore path before we depend on them).

### Phase 1: Emulator on a PC, no reflashing

- Hold the FC41D in reset (CEN low). Connect a 3.3 V USB-UART to the MCU side
  of the link. Run a **Python AT emulator** (pyserial) that implements §4,
  driven by the Phase 0 transcripts.
- This proves the MCU accepts a fake module and lets us iterate in seconds,
  not flash cycles.
- Deliverable: `tools/hame_at_emu.py`. It doubles as the reference
  implementation the C++ tests compare against.

**Exit:** the MCU boots, "joins Wi-Fi", "connects MQTT", answers `cd=01`, and
accepts BLE-pipe commands (runtime info, set DoD, timers) from the emulator,
for every generation you own.

### Phase 2a: BLE spike (can run in parallel with Phase 1)

On the lab unit's FC41D on the bench (or a cheap BK7231N plug), with no
battery: an ESPHome external component
on top of `bk72xx_ble` (BDK 3.0.78) that creates the `FF00`/`ff01`/`ff02`/`ff06`
service, and advertises as `HMA-1_xxxx`. Then:

1. Echo `ff01` writes back as `ff02` notifications.
2. Connect with nRF Connect.
3. Connect with esphome-b2500 running on a separate ESP32 as a BLE client.
4. Run 24 h with the ESPHome API, web server and Wi-Fi traffic all active.

**Exit:** a stable link under Wi-Fi load, and heap headroom of at least
~30 KB. Otherwise switch to the §5.6 fallbacks before Phase 3.

### Phase 2: ESPHome component on the bench

1. Build `hame_at` (§5.1) and the transport refactor of `b2500` (§5.2) in the
   esphome-b2500 repo:
   - `components/hame_at/`;
   - `components/b2500/` with transport-agnostic hubs;
   - no custom board JSON (use LibreTiny's `generic-bk7231n-qfn32`);
   - `examples/b2500-fc41d.yaml`.
2. Host tests replay the Phase 0 transcripts through `hame_at`
   (`tests/hame_at/`, g++, like `codec_tests`).
3. Bring up on the **lab unit's FC41D on the bench**. A second USB-UART with
   the Python "MCU simulator" replays the MCU side of the transcripts.
   - If the daughterboard can't be removed, skip the bench step.
   - Instead, flash in place with the MCU held in reset, and use the real MCU
     as the test partner.
4. Add a CI job that compiles `bk72xx` alongside the ESP32 builds.

**Exit:** the module passes the replay, exposes entities in HA, survives 24 h
soak (heap stable, no UART overruns at 115200 with
`LT_SERIAL_BUFFER_SIZE=8192`), and OTA updates itself.

### Phase 3: First real unit

1. Flash the FC41D: off-board if the daughterboard unplugs, otherwise in
   circuit with the MCU in NRST reset (Phase 0 procedure).
2. Soak for a week. Compare SOC/power/energy with a stock sibling on the same
   PV/load setup, and with an external esphome-b2500 reading the lab unit over
   BLE (if §5.6 works).
3. Roll out to the remaining units one at a time, generation by generation.
4. Test the restore-to-stock path again on the flashed unit.

**Exit:** a week stable; restore verified; a written flashing guide with
photos.

### Phase 4: Breadth

- MQTT termination modes (§5.3, `broker` first, `cloud` last).
- Venus and Jupiter are not part of the B2500 proof of concept: there is no
  hardware here. `hame_at` stays device-agnostic; see Phase 6.
- Web-generator support in esphome-b2500 (a "flash the module" path next to
  the "external ESP32 BLE" path).
- An optional, guarded local MCU-firmware update.

### Phase 5: No-open install (research; only after Phase 3 proves recovery)

On the Venus D, Hame module firmware **202409** accepts any image via
`AT+QWLANOTA=<url>` with no signature check. **202512** requires a
`QLSECFOTA!!!` ECDSA-P384 signature (sphings79 RE repo,
`VNSD_FC41D_Update_and_SoftAP.md`).

The B2500 MCU has `AT+QWLANOTA=%s`, and the BLE protocol has `0x24` "upload
fc41d fw" (noone2k wiki, fw ≥ 134). So on a unit still running 202409, the
phone could have the MCU point the module at a LibreTiny-built `.ota.rbl`
served on the LAN.

- LibreTiny's RBL uses Beken's default AES key, which the Quectel bootloader
  accepts; Rippleon's ESPHome OTA proves that.
- **Everything about the B2500 side of this is unverified**: the `0x24`
  payload and whether the MCU passes a user URL through.
- A failed boot means the wired recovery from Phase 0.
- Never try this on a unit whose module reports 202512 or later.

### Phase 6: All Marstek devices (the end goal; follow-up after the PoC)

The end goal is an FC41D replacement that gives full Home Assistant
integration for every Marstek device with this module, not just the B2500.

**What's already in place:**

- **The AT command set.** Every FC41D image in the hm2500 firmware emulator's
  survey uses only commands `hame_at` handles. That covers 15 device folders
  and 154 images: B2500 v1/v2/v3, Venus C/E, Venus E 3.0/D/A, Jupiter, and the
  CT002/CT003.
- **The BLE service.** All of them use the same `FF00` service with
  `ff01`/`ff02`/`ff06`.
- **Venus-specific behaviour.** MQTT self-echo, HTTP request headers and the
  retain flag are handled.

**What's still missing:**

1. **Per-family decoding and entities.** Only the B2500 has them (via
   esphome-b2500's codec). The others need ports of hm2mqtt's definitions
   (`venus.ts`, `venusEMini.ts`, `jupiter.ts`, `ct002.ts`, `hmiInverter.ts`,
   ...) or of their BLE protocols.
2. **Venus A's `TCP LISTENER`.** Only one Venus A build (1487) opens an FC41D
   TCP server ("tcp server open sucess", `+QISTATE: 11,"TCP INCOMING"`),
   apparently Modbus TCP over Wi-Fi; it is gone again in 1491 and later.
   Listeners are not supported, so that build's Wi-Fi Modbus would not work.

   Modbus otherwise does not touch the module:
   - **Modbus RTU** is the control MCU's RS485 task.
   - **Modbus TCP** (`Task_Modbus_tcp`, in every Venus E 3.0/D/A control
     image) runs on the CH395 Ethernet controller.
   - **The Wi-Fi local API** (UDP JSON-RPC: `Marstek.GetDevice`,
     `ES.GetMode`/`SetMode`, `BLE.GetStatus`...) goes through the module's
     `UDP SERVICE` sockets, which `hame_at` passes through. A wired Venus may
     send even MQTT through the CH395 ("[CH395] MQTT close socket").
3. **Multiple MQTT client indices.** Venus and Jupiter pass the client index as
   `%d`. `hame_at` keeps one session; whether any firmware opens a second
   client concurrently is unknown.
4. **Hardware access per family.** Where the FC41D sits, whether it is
   flashable, and which UART pins it uses.
5. **CT002/CT003 certificates.** These expect factory certificates in the
   module. With none reported they upload them from their own SPI flash
   (firmware emulator finding); unverified on hardware.
6. **Families with no FC41D commands.** Jupiter Plus (JPLS) and the HMI
   microinverters show no FC41D AT commands in their images at all: a
   different module, or encrypted images. Out of scope until that is known.

### Deeper access beyond MQTT, BLE and the local API (ideas, 2026-11-03)

Modbus RTU (RS485) and Modbus TCP (CH395 Ethernet) bypass the module on the
Venus. These are the other ways in, ordered by effort.

1. **Map every command the MCU parses (software only).** The images handle
   more than hm2mqtt uses:
   - Venus: MQTT "Get INV DEBUG info" (dumps `g_vns_inv_debug`: work mode,
     power limits, allow flags, error state), `debug_mode=1`, "Set dev jump
     ctl", factory-test flags, `mars_debug`.
   - B2500: a register dump (`a0=..af=,b0=..`); per lucavb's exporter,
     `cd=206` (calibration) and `cd=221` (settings). Also esphome-b2500's BLE
     `0x01` debug mode.

   Find the `cd=` and BLE dispatch tables in the firmware emulator (statically,
   or by sweeping every command id in emulation, which is safe). Then expose
   the useful ones through `hame_at`. Needs nothing beyond what is built.
2. **A raw console in Home Assistant (software only).** Services to inject
   any `cd=` command or BLE frame and to stream all of the MCU's traffic.
   `hame_at` already has the actions; this adds a service and a log stream.
3. **The MCU's ROM bootloader is on the module's UART.**
   - The N32G45x boot loader uses USART1 (user manual §2.4), which is the UART
     the FC41D is wired to (firmware emulator profiles).
   - B2500 firmware jumps into the ROM ISP loader itself when a settings flag
     is set (bit 6 of byte 0x12), or when its settings page is erased (HMB).
   - Hame's module firmware has `AT+HMIOPEN`, which toggles module GPIO6/7 and
     re-inits the UART; that could be BOOT0/NRST.

   So the module may be able to back up the MCU flash (unless read-protected)
   and install firmware locally, official or custom. The risk is high;
   recovery goes through the SWD header.
4. **Spare FC41D pins (small hardware mods):**
   - **MCU debug console.** The images print extensive logs (the CT00x on a
     separate USART2). One wire from the MCU's log TX to the FC41D's free
     UART2 RX would stream the console to Home Assistant.
   - **SWD through the module.** The B2500 board has an SWD header (NRST,
     SWDIO, SWCLK). Wired to three spare FC41D GPIOs, the module could
     bit-bang SWD and act as a wireless debugger:
     - read live RAM: every internal value, including what Modbus would
       expose, with variable maps from the firmware emulator's analysis;
     - halt and inspect the MCU;
     - back up and restore its flash.

     Read protection (RDP L1) blocks flash access over SWD; whether RAM stays
     readable needs checking.
   - **Phase 0 addition:** read the N32's option bytes over the SWD header
     with a normal probe, to learn the RDP level. It decides ideas 3 and 4.

### Phase 7: More than MQTT and the local API (research)

The module's only certain link is the MCU's USART1 (firmware emulator
profiles: B2500, Jupiter, CT00x). Ways to get more out of it, by risk:

1. **Everything the firmware already accepts (no risk).** Hidden or
   undocumented commands on the channels the module carries:
   - `cd=` codes (e.g. HMJ `cd=206` calibration dump, `cd=221` settings,
     `cd=222` CT state);
   - BLE command ids and `ff06` (`AA` frames);
   - the Venus/Jupiter `…/device/%s/debug/ctrl` topic.

   Enumerate them by running each image in the hm2500 firmware emulator
   (handler tables, command fuzzing) and map which internal settings each
   channel reaches. Settings that are Modbus-only on Venus may have BLE/MQTT
   setters too ("[BLE] Set eps enable", "[MQTT] Generator enable", "Set local
   api port"...).
2. **Be the cloud.** Device-config answers steer the device: `getDeviceFire`
   output limits, schedules/policies, `getDevicesApply`, SOC. Mind regulatory
   limits (800 W).
3. **Be the meter.** The battery polls its CT002/Shelly through the module's
   sockets. The module can answer those polls itself with values from Home
   Assistant (AstraMeter's CT002/Shelly emulation is already C++).
4. **The MCU's ROM bootloader over the same UART.** The N32G45x ROM ISP loader
   "uses USART1 and USB (DFU)" (user manual §3), and the FC41D is on USART1.
   - **Entry** needs BOOT0 or a software jump. Old-layout B2500 builds jump to
     the ROM bootloader when bit 6 of byte 0x12 of their settings record is set
     (firmware emulator, `e0f7d98`). If any command sets it, the module could
     enter ISP and read/write the MCU flash entirely in software.
   - **Read protection (RDP)** is unknown. L1 blocks reads but allows erase
     and programming.
   - **Recovery** from a bad flash needs BOOT0/SWD, i.e. opening the case
     (the SWD header is on the board).
5. **Modified MCU firmware through the normal OTA path.** The MCU downloads
   its own updates through the module (`allow_mcu_ota`). Same payoff and risk
   as 4: e.g. a build with a debug shell, or Modbus registers over the module
   UART.
6. **Module GPIOs.** Hame's `AT+HMIOPEN` lets a TCP peer drive FC41D GPIO
   6/7. The Venus control firmware never sends it, and the wiring is unknown
   (sphings79 notes). If those pins reach the MCU's BOOT0/NRST on a board,
   ESPHome can drive them directly. Check by continuity in Phase 0.

The MCU's debug consoles (Venus logs, CT USART2) are on other UARTs and not
reachable without wires, except through route 5.

## 7. Repo placement

- **Code:** this repository (marsmod): the components, device profiles,
  example firmware, bench tools and host tests. It started in esphome-b2500,
  which keeps the ESP32 firmware that talks to the battery over BLE.
- **Firmware emulator:** marsemu, which runs the original MCU images and can
  use a real module on its UART (`--module-serial`).
- **Research artefacts** (captures, dumps, board photos, procedures that
  reference NDA datasheets) stay private.
- **Never redistribute** stock module dumps or MCU images publicly, as
  Rippleon also doesn't. MCU images embed the cloud TLS client key.

## 8. Open questions (answer in Phase 0/1)

1. Is there a physically safe way to reach the FC41D's UART and CEN without
   desoldering? Is there a pogo-pin route?
2. ~~What exactly does `AT+QBLETRANMODE=ff02` do?~~ Transparent mode at once
   until `+++`; phone writes on any characteristic reach the MCU raw in
   either mode (§4.1).
3. How does the MCU detect that the module died or rebooted (`ready` banner?
   periodic `AT`?), and what timeouts does it use? This gets an emulator stuck
   if wrong.
4. Does the MCU require the `QVERSION` string to match something, e.g. a
   module-OTA decision?
5. Which MAC does the MCU use as device id: `QBLEADDR?`, or the Wi-Fi MAC? Is
   the BLE MAC the Wi-Fi MAC + 1/+2 on the stock firmware, and can LibreTiny
   reproduce it?
6. Does the HMJ (B2500-D, GD32/STM32-class MCU per the exporter project) have
   the same board layout and FC41D access as the N32G452 boards? Does its BLE
   channel carry binary `0x73` frames like v1/v2, or `cd=` text, as the
   exporter's docs suggest?
7. Does v1 (HMB) behave differently enough (no UDP/TCP sockets in the AT
   strings, older MQTT) to need its own handler set?
8. Can the module-side emulator stay responsive enough that the MCU never
   triggers its own module-reset (it has `AT+QRST`; does it also toggle CEN?)?

## 9. Safety and legal

- **The board sits on a ~51 V LiFePO₄ pack.** `P-` is pack negative.
  - Use an **isolated** USB-UART, or a battery-powered laptop, so that no
    earth/ground loop runs through the PC.
  - Disconnect PV and the inverter outputs.
  - Never short `P-` to anything else.
  - Expect the board to stay powered while the pack is connected.
- Flashing the module can't damage the BMS directly. A module that never
  answers may make the MCU retry and reset forever, but should not stop
  battery protection, which is in the AFE/MCU. **Verify this in Phase 1**
  (hold CEN low and watch the unit behave).
- Reverse engineering for interoperability is permitted under EU Directive
  2009/24/EC Art. 6 (as cited by hame-relay and Rippleon). Don't ship
  Hame's firmware, certificates or keys.
- Warranty is likely void. The guide must say so up front.
