# marsmod design notes

What the battery's MCU expects from its Wi-Fi module, what a stock module
actually sends, and why marsmod is built the way it is. The README covers
using marsmod; this is the background and the reference behind it, plus the
open research.

Firmware versions below (`HMA-1/V255`, `FC41DAAR18A04M02_HM`, …) are
Marstek's and Quectel's own names. Nothing here comes with firmware images,
dumps or certificates; see [Safety and legal](#8-safety-and-legal).

## 1. Background

marsmod follows [RAR/esphome-rippleon-ev](https://github.com/RAR/esphome-rippleon-ev),
which replaced the Wi-Fi module firmware of a Rippleon EV charger with
ESPHome. The B2500 is built from the same two chips:

| | Rippleon ROC001 | B2500 (all generations) |
|---|---|---|
| Main MCU | Nations N32G45x | Nations **N32G452** |
| Wi-Fi/BLE | Quectel **FC41D** (BK7231N) | Quectel **FC41D** (BK7231N) |
| MCU ↔ module | Quectel AT over UART | Quectel AT over UART (format strings in every firmware image) |

As with the Rippleon, the MCU is not touched: BMS, inverter control and
safety logic stay stock. Only the FC41D is reflashed with ESPHome (LibreTiny
`bk72xx`), and it **pretends to be Quectel's AT firmware** towards the MCU
while serving Home Assistant over the ESPHome API.

**The firmware family is uniform.** The same AT command set (`AT+QMT*`,
`AT+QBLE*`, `AT+QHTTP*`, `AT+QIOPEN`) appears in the images of HMB (B2500
v1), HMA/HMK/HMF (v2), HMJ (v3), HMG (Venus) and HMM/HMN (Jupiter). One AT
emulation serves the whole product line; only the meaning of the payloads
differs per device. The B2500 comes first; the rest is §5.

### 1.1 What the Rippleon project did

- Flashed the FC41D's BK7231N **over UART only** with `ltchiptool`. The FC41D
  main UART pads 19/20 are also the link to the MCU. The procedure is "CEN-tied
  + bootstrap"; afterwards ESPHome OTA works normally.
- Needed a custom board JSON: the Quectel bootloader stages OTA at
  `0x132000`, not Tuya's `0x12A000`, with `bkcrypt_coeffs: 00000000…` (no
  flash encryption key on the FC41D).
  - marsmod doesn't need it. LibreTiny ≥ 1.13 (PR #379) ships
    `generic-bk7231n-qfn32`, whose download partition is at `0x132000`, with
    no Tuya crypt coefficients.
  - Rippleon's own JSON (`0x132000+0xAE000`) overlaps its calibration/kvs
    area, so don't copy it.
- Sniffed MCU↔module AT traffic at boot to learn which commands the MCU sends.
- Wrote two external components: `rippleon_at` emulates the AT firmware, and
  `rippleon_charger` speaks the charger's app protocol over the virtual BLE
  pipe that `rippleon_at` provides.
- Built with `-DLT_SERIAL_BUFFER_SIZE=8192`, because `uart.rx_buffer_size` is
  ignored on bk72xx. Their notes report the BK RX FIFO **dropping 16–32
  leading bytes of long AT lines under load**, and logging big bodies at
  115200 overflowing the UART. marsmod receives the MCU's UART into its own
  buffer instead: LibreTiny's serial buffer loses count under load (see
  `components/hame_at/rx_ring.h`), which may also explain those drops.
- Kept two 2 MiB flash dumps for restore, and did not redistribute stock
  firmware.

### 1.2 Other prior art

- **[lucavb/prometheus-marstek-mqtt-exporter](https://github.com/lucavb/prometheus-marstek-mqtt-exporter)**
  (MIT, Go) reverse engineered the **HMJ-2 / B2500-D** firmware from the MCU
  side:
  - The MCU drives the FC41D "entirely by AT commands" and runs no TCP/IP
    stack of its own. It identifies the HMJ MCU as **STM32F1/GD32F103-class**,
    so the MCU, and probably the board layout, differ per generation.
  - **LAN CT meter:** the MCU speaks **Shelly Gen2 JSON-RPC**
    (`EM.GetStatus`, `EM1.GetStatus`) over an `AT+QIOPEN` TCP socket, so
    socket passthrough is mandatory.
  - **Cloud HTTP:** `setB2500Report` sends a burst every ~15 s for ~8 min
    after boot, then about every 10 min; its `v=` parameter is AES-128-ECB
    with a fixed key. `getDateInfo` runs once per boot, `puterrinfo` on
    events. The repo ships a Go cloud emulator.
  - **MQTT:** `cd=221` (settings snapshot), `cd=206` (calibration) and
    `cd=222` (CT state) exist besides `cd=1`.
  - **MCU OTA over BLE** is protected only by a byte sum, so any BLE client in
    range can reflash the MCU. (It names `ff06`; in marsemu it goes over `ff01`,
    see 3.2.)
- **AstraMeter `docs/marstek-mqtt-http.md`**: the CT002/CT003 side of the same
  cloud: MQTT bring-up over AT, topic layout, and the `getDateInfo` reply
  format `_YYYY_MM_DD_hh_mm_ss_…`.
- **hame-relay `docs/device-matrix.md`**: which broker, topic prefix and
  topic-id encryption each device and firmware uses.
- **hm2mqtt** decodes the `cd=` payloads and builds commands for every device
  type. The B2500 profile in `devices/` is generated from it.
- **[sphings79/Marstek-Venus-Firmware-Reverse-Engineering](https://github.com/sphings79/Marstek-Venus-Firmware-Reverse-Engineering)**:
  Hame's FC41D builds and their extensions (§3.2).

## 2. B2500 hardware

- **MCU:** N32G452, Cortex-M4F, 256 KB flash.
- **Wi-Fi/BLE:** Quectel FC41D (BK7231N).
- **BMS AFE:** SinoWealth SH367309.
- **Board headers:**
  - an MCU **SWD header**: `P-`, `NRST`, `M-VCC`, `SWDIO`, `SWCLK`, `P-`;
  - a **UART header**: `P-`, `U1RX`, `U1TX`, `M-VCC`;
  - `P-` is pack negative, i.e. ground for logic but **not earth**; see §8.
- **Hame's "update tool"** is a USB-UART board with `BOOT/TX/RX/VCC/GND`, so
  the N32G452 can also be serviced over its UART bootloader. NRST on the SWD
  header can hold the MCU in reset, which keeps its TX line quiet while the
  FC41D is flashed on the shared UART.
- **FC41D daughterboard.** The
  [noone2k hm2500pub teardown](https://github.com/noone2k/hm2500pub/wiki/Teardown)
  (V2 unit) shows the FC41D on a small board marked **`B2500-FC41D-MK-V1.1`**,
  with its own buck converter and pin headers into the main board. An
  unpopulated ~6-pad row on its edge may be a programming header. V1 units
  use an external antenna on a pigtail that tears easily when the top is
  lifted. If the board unplugs, the module can be flashed on the bench, with
  no MCU on the bus and no 51 V pack in reach.
- **Module firmware is a Hame build of Quectel's AT firmware**
  (`FC41DAAR18A04M02_HM` 202409090159, `FC41DAAR18A05M02_HM` 202512040647).
  - Hame added `AT+HMIOPEN` (a TCP tunnel), a "connect_key", and default
    station credentials **`hellow` / `12345678`**. Those strings are in every
    B2500 MCU image, so the MCU probably treats them as "not provisioned":
    the emulator must never report that SSID.
  - B2500 MCU images use neither `AT+HMIOPEN` nor `AT+QFOTA`.
  - B2500s are reported on module version 202409090159
    ([akkudoktor wiki](https://akkudoktor.net/t/wiki-marstek-b2500-bkw-speicher-infosammlung/37734)).

## 3. What the MCU expects from the module

Extracted with `strings` from `HMA-1/V255`, `HMB-1/V144`, `HMJ-2/V118` and
`HMG-50/V154`, and checked by running the real MCU images in
[marsemu](https://github.com/tomquist/marsemu). Quectel's
[AT commands manual](https://developer.quectel.com/doc/shortrange/FC41D/en/Resources/AT-Firmware/AT-Commands-Manual.html)
covers every command except `QBLETRANMODE`.

| Group | Commands the MCU sends | What marsmod does |
|---|---|---|
| System | `AT+QRST`, `AT+QVERSION`, `AT+QWLANOTA=<url>` | `QRST` gives a fake reboot banner. `QVERSION` returns `module_version` (the MCU reports it to the cloud as `fcv`/`fc4_v`). **`QWLANOTA` is answered with `ERROR` and never executed**, so the cloud can't overwrite marsmod. |
| Wi-Fi | `AT+QSTAAPINFODEF=<ssid>,<pwd>`, `AT+QSTAST`, `AT+QGETWIFISTATE`, `AT+QGETIP=station` | ESPHome's `wifi:` owns the radio. It takes the credentials while a phone is connected over BLE. `QWSCAN` lists the networks in range, or the configured one: the Jupiter and the Venus E Mini set up BLE only once it lists any. The real state, SSID, RSSI and IP are reported, with `+QSTASTAT` URCs on connect and disconnect. |
| BLE | `AT+QBLEINIT=2`, `AT+QBLEADDR?`, `AT+QBLENAME=<type>_<4 hex>`, `AT+QBLEGATTSSRV=FF00`, `AT+QBLEGATTSCHAR=ff01/ff02/ff06`, `AT+QBLEADVPARAM`, `AT+QBLEADVSTART`, `AT+QBLETRANMODE=ff02` (not in the manual), `AT+QBLEGATTSNTFY=ff02,<len>,<hex>` | Mapped onto `bk72xx_ble_server`; see §4.3. `QBLEADDR?` **must return the stock BLE MAC** (`ble_mac`): the MCU derives its device id, BLE name and cloud identity from it. |
| MQTT | `AT+QMTCFG`, `AT+QMTOPEN=0,"host",port`, `AT+QMTCONN=0,"id"[,"user","pwd"]`, `AT+QMTSUB=0,1,"…/App/<id>/ctrl",0`, `AT+QMTPUB=0,0,0,0,"…/device/<id>/ctrl",len,"<payload>"`, `AT+QMTCLOSE` | The session ends on the module and is forwarded to the cloud; see §4.1. |
| TLS | `AT+QSSLCERT="CA"/"User Cert"/"User Key",2,<len>` + raw bytes, `AT+QSSLCERT?`, `AT+QSSLCFG` | The PEMs are kept for the cloud link; see §4.1. |
| HTTP | `AT+QHTTPCFG="url"/"sslctxid"`, `AT+QHTTPGET=60`, `AT+QHTTPPOST=<len>,120,120`, `AT+QHTTPREAD=60` | **Time sync comes from here**: `getDateInfo<region>.php` answers `_YYYY_MM_DD_hh_mm_ss_…`. Each kind of request is forwarded or answered on the module (README, "Cloud access"). Venus also polls local P1 meters over plain HTTP. |
| Sockets | `AT+QIOPEN=1,"UDP SERVICE",…` / `"TCP"`, `AT+QISEND`, `AT+QIRD`, `AT+QICLOSE` | Real passthrough over lwIP sockets. This is how v2/v3/Venus talk to CT meters and local energy meters. `+QIURC: "recv",…` and `"closed"` as the stock module sends them. |

The manual's URC section defines the formats the MCU parses: `+QMTRECV`,
`+QMTSTAT`, `+QBLESTAT`, `+QSTASTAT`, `+QIURC`, `+QHTTPGET`. The current
online manual documents `AT+QBLETRANMODE=<uuid>[,<state>]`: while a central is
connected, UART bytes from the MCU go out as notifications on that UUID; the
mode ends on disconnect (`state=1` re-enters it on the next connection), and
`+++` exits it.

Real firmware deviates from the manual in places, and captures win:

- `+QSTASTAT:` sometimes has a space and sometimes not.
- `+QBLEMTU:<517>` prints literal angle brackets.
- Rippleon's MCU published with a `>` prompt and Ctrl-Z, not the inline
  `QMTPUB` form.

Running the real MCU images in marsemu showed more details the MCU depends on:

- `+QHTTPGET` must come about 300 ms after `OK`. Sent at once, the B2500
  retries every 15 s, blocks the module for 10 s each time, and loses its CT
  meter.
- The clock reply needs its trailing `04_0_0_0`, and `getDeviceFire` carries
  the output limits; both are answered as Marsrelay does.
- Wi-Fi is announced only once the MCU has been idle for 2.5 s, with `GOT_IP`
  300 ms later.
- `AT+QVERSION` includes the build date (`...HM.bin_202409090159`).
- `AT+QSSLCERT?` lists `"<kind>",<exists>` per kind in one block. Module
  builds 202406141323 and 202409090159 send no checksum; later builds append
  one. The B2500 looks for `"User Key",1`; the CT meters compare the whole
  reply.
- Payload commands are length-prefixed and may be binary.

### 3.1 Per generation

From the latest images' strings (`HMA-1/V255.2`, `HMB-1/V144.1`,
`HMJ-2/V118`):

| | HMB (v1) | HMA (v2) | HMJ (v3) |
|---|---|---|---|
| BLE (`QBLE*`, incl. `QBLETRANMODE`), Wi-Fi, `QVERSION`, `QRST`, `QWLANOTA` | ✔ | ✔ | ✔ |
| MQTT + `QSSLCERT`/`QSSLCFG` | ✔ (`hame_energy/` only) | ✔ (`hame_energy/` only) | ✔ (**both** `hame_energy/` and `marstek_energy/`) |
| HTTP (`QHTTP*`) | ✔ | ✔ | ✔ (+ `setB2500Report`, local `http://%s/v1/json`) |
| Sockets (`QIOPEN`/`QISEND`/`QIRD`/`QICLOSE`), `QGETIP` | — | ✔ (one UDP service + one TCP) | ✔ (UDP service + **two** TCP sockets, `QISTATE?`) |
| LAN meter | — | CT via UDP | CT via UDP + **Shelly Pro 3EM / EM gen3 / Pro EM50 JSON-RPC** over TCP |

### 3.2 Captured from a stock module (FC41D-TE-B, 2026-11-04)

`tools/fc41d_probe.py` against the eval kit's module. It runs Quectel's
**generic** build `FC41DAAR03A09M02.bin_202406260343`, not Hame's
`FC41DAAR18A04M02_HM`, so this is close to, not identical with, what a
battery's module sends. A flash dump of that module (not published: its
config sector at 0x1E0000 holds the module's MAC and RF calibration) confirms
the build: "build at Jun 26 2024 03:42:58", app image up to 0x118000 (32 data
+ 2 CRC bytes per 34-byte block), OTA area empty, no Hame or Marstek strings.

**Hame's build** is in sphings79/marstek-firmware-archiv
(`firmwares/VNSD-0/FC41D/202409090159/…_HM_HIE_FC41D_remote_ota.rbl`, the
file `AT+QWLANOTA` downloads): an RT-Thread RBL package, algo 0x102 =
AES-256-CBC with Beken's default key/IV over gzip, version
`FC41DAAR18A04M02_HMV02`, built "Sep 9 2024 01:59:17", 1,015,440-byte app. It
is the generic Quectel firmware plus Hame extensions: `AT+HMIOPEN` (a TCP link
to Hame, "hame_tcp"), `AT+QBLESEND`, `AT+QWDG` (module watchdog), `AT+QGMR`,
`AT+QSETBAUD`, `+QFOTASTA:` URCs during OTA, and a `QBLEGATTSCHAR` query. No
MCU image uses those. **Every `+Q` format string is the same as in the
generic build except one:** push-mode socket data is
`%s+QIURC: "recv",%d,%d,"%s",%d%s` (generic: a comma after the port).
Responses (`OK`/`ERROR`) are the same as in the generic build: run in marsemu's
FC41D emulation, the Hame build answers with a bare `OK\r\n` too.

- **Framing.** Responses have no leading CRLF: `OK\r\n`,
  `+QVERSION:…\r\nOK\r\n`. Unsolicited output does: `\r\nready\r\n`,
  `\r\n+QHTTPGET: 0,200\r\n`, `\r\n+QMTOPEN: 0,-1\r\n`, `\r\n+QIOPEN: 1,0\r\n`,
  `\r\n+QIURC: …`, `\r\nCONNECT\r\n`. Exception: `+QSTASTAT:…\r\n` has none.
  `+++` is answered with a bare `OK\r\n`, after less than 20 ms of silence: a
  B2500 V138.3 sends its next command after 80 ms.
- **marsmod answers the same way.** An HMI microinverter never gets past
  `AT+QGETIP` if the answer starts with a CRLF. Bare answers have a catch that
  the stock module shares: an MCU loses an MQTT message, and with it a pending
  HTTP result, if the message arrives during an HTTP exchange, right after a
  command or together with others. With polls from Home Assistant that would
  happen often, so marsmod holds messages back until the MCU listens, for at
  most 5 s if it never pauses.
- **System.** `ATE0`/`ATE1` → `ERROR`; unknown commands → `ERROR`;
  `AT+QECHO=0` → `OK`. `ready` ~1.1 s after reset (after two glitch bytes
  `ff 00`), and the module is deaf until then: the CT003 relies on that after
  `AT+QRST`. `+QVERSION:` and `+QWLMAC:` without a space; MACs lower case.
  `QBLEADDR` is the Wi-Fi MAC with different last two bytes
  (`aa:bb:cc:00:11:22` / `aa:bb:cc:00:11:23`), so it cannot be derived:
  copy it from the stock module.
- **TLS.** `QSSLCERT?` with nothing stored: three lines
  `+QSSLCERT: "CA",0` … without a checksum (build 202406260343 lies between
  the two builds known to send none).
- **Wi-Fi.** `QSTAAPINFO` → `OK` after 145 ms, `WLAN_CONNECTED` 3.2 s later,
  `GOT_IP` 100 ms after that. `QGETWIFISTATE` is key=value in the generic
  build too: `+QGETWIFISTATE:ssid=x,bssid=…,rssi=-79,channel=1,cipher_type=CCMP`;
  `ERROR` while down. `QGETIP` while down: all fields `0.0.0.0` and `OK`.
- **HTTP.** `+QHTTPGET: 0,200` (no length) 90 ms after `OK` on a fast network.
  `QHTTPREAD`: `\r\nCONNECT\r\n<body>OK\r\n\r\n+QHTTPREAD: 0\r\n`; the body
  runs straight into `OK`. A second `QHTTPREAD`, or one before the result, gets
  `ERROR` (seen in marsemu with the stock image). A B2500 V121 reads until then
  and otherwise restarts the module after 20 s. The real getDateInfo answer is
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
  `+QIRD: 5,"192.168.1.20",51494\r\nhello\r\nOK`; `QICLOSE` → `OK` then
  `\r\n+QIURC: "closed",1`. Push mode (access mode 1, as the B2500 opens it):
  `\r\n+QIURC: "recv",1,5,"192.168.1.20",59208,\r\nhello\r\n` (comma after
  the port). `QISEND=1,4,"pong","<ip>",<port>` → `+QISEND: 4\r\nOK`; the
  prompt form with a destination (`QISEND=1,5,"<ip>",<port>`) → `ERROR`.
  `QISTATE?` → `+QISTATE: 1,"UDP SERVICE","<own ip>",0,12345,2`.
- **BLE.** `QBLESTAT` → `NOINIT` / `ADVERTISING` / `CONNECTED` /
  `DISCONNECTED` / `NOADVERTISING` (after `QBLEADVSTOP`; a Venus or Jupiter
  with Bluetooth turned off in the app relies on it); `QBLEADVSTART` takes 150–380 ms. A phone connecting:
  `+QBLESTAT:CONNECTED\r\n`, then `+QBLEMTU:<512>\r\n` 65 ms later (no
  leading CRLF on either, brackets literal). `QBLEGATTSCHAR` makes every
  characteristic **write + notify** (no read, no write-without-response).
  That is Quectel's generic build. Hame's builds (seven images in marsemu) are
  the opposite: **write-without-response + notify**, and a write with response
  gets error 03. marsmod takes both.
  With the probe as the central (bleak, `--ble`):
  - **Phone writes reach the UART as raw bytes, no URC**, ~45 ms later, in
    AT mode and in transparent mode alike, for ff01 and (this build) ff06. Even the CCCD
    write that enables notifications arrives as `01 00`.
  - In Hame's builds `ff06` never reaches the UART (marsemu): it is a channel to
    the module itself. Frames `AA <len> <type> <data> <sum>` switch P6/P7 (type
    1) or set the UART speed (type 2); the answer is `AA 01 <result> <sum>` on
    ff06. No app function is known to use it, and anyone in range could, so
    marsmod answers every write with the stock module's refusal, `AA 01 02 03`,
    and the MCU does not see it either. MCU updates (B2500, Jupiter) go over
    ff01.
  - `AT+QRST` ends the phone's connection, and there is no advertising until the
    MCU has set Bluetooth up again, 3 s later (marsemu, CT002 and CT003).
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

## 4. How marsmod is built

The README's "How it works" has the overview and the diagrams. The design
decisions behind it:

- **`hame_at` is plain C++ at its core.** The AT engine, the FC41D emulator
  and the MQTT/cloud link have no ESPHome dependency, so `tests/` builds and
  runs them with the host's `g++` against captured transcripts. Handlers are
  registered per command family. Unknown commands are logged loudly.
- **The MCU's UART is read into marsmod's own ring buffer**, filled from the
  UART interrupt (`rx_ring.h`), because LibreTiny's serial buffer loses its
  count under load.

### 4.1 MQTT and the cloud

The MCU's MQTT session always ends on the module, so the MCU is always
"connected" and local polling and control never depend on the internet.

- **Local.** `hame_auto` (or `hame_device`, with a profile in YAML) injects
  polls and commands via `+QMTRECV` on the topic the MCU subscribed to, and
  decodes every `QMTPUB` into entities. See 4.4.
- **Cloud forwarding** (`cloud: true` by default, also a switch in Home
  Assistant). marsmod opens a real MQTT session to the Hame cloud with
  exactly what the MCU sent: host and port (`QMTOPEN`), client id, user and
  password (`QMTCONN`), TLS settings (`QMTCFG "ssl"`, `QSSLCFG`), and the CA,
  client certificate and key (`QSSLCERT` uploads). MCU publishes go upstream
  verbatim; cloud messages on the MCU's subscriptions are delivered to the
  MCU, merged with the local ones. The Marstek app keeps working remotely.
  - **On by default:** a flashed unit behaves like a stock one towards the
    cloud and the app. `cloud: false` or the switch turns it off.
  - **Topics, broker choice and topic-id encryption are the MCU's.** They are
    forwarded unchanged, so none of hame-relay's device matrix is needed on
    the module.
  - **The cloud link has its own reconnect loop** and never touches the MCU's
    session state, so a cloud outage doesn't disturb local control.
- **Certificates** are stored in flash, like in the stock module, never logged
  and never exposed through the API. The MCU uploads them only when it starts
  itself; if they were gone after a restart of the module alone (update,
  watchdog, `reboot_timeout`), the cloud link would stay down until then.
- **A restart of the module alone** goes unnoticed by a B2500: it keeps using
  sockets but never opens a new MQTT session, with the stock module either.
  If the MCU has not sent `AT+QMTOPEN` 45 s after `GOT_IP`, marsmod sends
  `+QMTSTAT: 0,1` (session lost), and the MCU connects again. A B2500 V121 to
  V124 ignores that. For those, `hame_at` keeps the last session (client id,
  topics) in flash and goes on with it 10 s after the first hint. Any sign that
  the MCU sets itself up (`QMTCFG`, `QMTOPEN`, a certificate deleted or
  uploaded, `QRST`) discards it.
- **TLS on the BK7231N.** ESPHome's `mqtt:` TLS is ESP32-only, so `hame_at`
  has a small MQTT 3.1.1 client on the SDK's mbedTLS 2.6. The README's "Known
  limits" has the cipher suites, memory and handshake times.
- **HTTP** follows the same master switch, per kind of traffic
  (`cloud_access`, see the README).
- **MCU firmware updates** arrive through the cloud: the MCU fetches the
  image itself through `QHTTPGET/QHTTPREAD`. They are answered locally with
  an error unless `allow_mcu_ota: true`. Bricking the MCU is far worse than
  bricking the module.

### 4.2 Wi-Fi, time, identity

- **Wi-Fi:** ESPHome's `wifi:`, without an access point. The app pushes the
  network over BLE (cmd `0x05`) and every MCU passes it on with
  `QSTAAPINFODEF`; `hame_at` saves it in ESPHome and joins.
  - Only while a phone is connected: the meters and the HMI send a test network
    of their maker's by themselves, and a B2500 "hellow" after a reset.
  - A B2500 repeats the command until it is online, so repeats do nothing. A
    Venus and an HMG go back to the last network after some seconds.
  - The key is derived before the join starts. The SDK does that in a thread of
    its own, and a join that needs the key earlier can hang for 46 seconds.
  - Most MCUs set BLE up once, when they start. After a restart of the module
    alone, `hame_at` advertises again by itself after 45 seconds, with the last
    name or, after the first installation, its own.
- **Time:** SNTP in ESPHome, served to the MCU as the `getDateInfo` reply.
- **Identity:** `QBLEADDR?` returns `ble_mac` and `QVERSION` returns
  `module_version`. Getting these wrong changes the device id the MCU puts in
  its topics and its binding in the app.
- **Module OTA:** ESPHome's own. `QWLANOTA` from the MCU is refused.

### 4.3 Bluetooth

ESPHome has BLE on BK72xx since 2026.8, but only as a central: `bk72xx_ble`
(the controller) and `bk72xx_ble_tracker` (a scanner). It needs beken-bdk
3.0.78; 3.0.33 can crash at boot with BLE compiled in. While BLE is active,
Wi-Fi power saving is forced off.

The BDK has a GATT **server** API, and LibreTiny already compiles and links
Beken's BLE stack (`libble_bk7231n.a`): `bk_ble_create_db()` for a custom
service, the advertising calls, `bk_ble_send_ntf_value()` for notifications
and `ble_set_notice_cb()` for writes, connects and disconnects.
`bk72xx_ble_server` builds a GATT server on top of `bk72xx_ble` with it, and
`hame_at` maps the MCU's `AT+QBLE*` setup onto it (init, name, `FF00`, three
characteristics, advertising parameters, start):

- the MCU's notifications (`QBLEGATTSNTFY`) go out over the air to the phone;
- phone writes go to the MCU as raw bytes, exactly as the stock module does;
- the Marstek app keeps working locally over Bluetooth.

The phone and `hame_device` share one MCU, so `hame_device` polls again after
the app changes something over Bluetooth (`ble_refresh`), since the MCU
answers those changes over Bluetooth only.

The Bluetooth stack in `libble_bk7231n.a` is built for **one connection**:
its per-connection tables (`gapc_env`, `gattc_env`, `l2cc_env`) each hold a
single entry. A second simultaneous central would need a library built by
Beken with more.

### 4.4 One image for all devices

`hame_auto` describes every device family. Three things made them fit:

- **Tables instead of generated code.** ESPHome generates about 550 bytes of
  code and strings per entity. Here an entity is a record of a few bytes plus
  its name, and strings are shared. One small engine (`profile.cpp`) reads
  them. The image with all families is as large as the one with the B2500
  alone in YAML.
- **Entity slots instead of entities.** ESPHome's entity lists are filled at
  startup. The module therefore saves which entities the device has and
  restarts once. The slots are static arrays sized for the largest device.
- **Leaving out what this module never uses**: the C++ unwinder with its
  tables (there are no exceptions, and a crash is reported by address), and
  the unrolled SHA-256.

The limit is the update, not the app partition: the packed image has to fit
the download partition of 679,936 bytes. `pio_update_size.py` fails the build
if it does not.

An entity's object id is a hash of its kind and name, so it survives changes
to the tables. An entity that has been learned stays until the device's
firmware version changes. Otherwise a value that comes and goes would restart
the module each time.

## 5. Other Marstek devices

The goal is full Home Assistant integration for every Marstek device with
this module, not just the B2500.

**Already in place:**

- **The AT command set.** Every FC41D image in marsemu's survey uses only
  commands `hame_at` handles: 15 device folders and 154 images, covering
  B2500 v1/v2/v3, Venus C/E, Venus E 3.0/D/A, Jupiter, and the CT002/CT003.
- **The BLE service.** All of them use the same `FF00` service with
  `ff01`/`ff02`/`ff06`.
- **Venus-specific behaviour.** MQTT self-echo, HTTP request headers and the
  retain flag are handled.
- **Entities** for all families, following hm2mqtt's definitions and compared
  with hm2mqtt on what the real MCU firmware reports in marsemu.

**Still missing:**

1. **Venus A's `TCP LISTENER`.** Only one Venus A build (1487) opens an FC41D
   TCP server ("tcp server open sucess", `+QISTATE: 11,"TCP INCOMING"`),
   apparently Modbus TCP over Wi-Fi; it is gone again in 1491 and later.
   Listeners are not supported, so that build's Wi-Fi Modbus would not work.
   Modbus otherwise does not touch the module: Modbus RTU is the control
   MCU's RS485 task, and Modbus TCP runs on the CH395 Ethernet controller. The
   Wi-Fi local API (UDP JSON-RPC: `Marstek.GetDevice`, `ES.GetMode`/`SetMode`,
   `BLE.GetStatus`…) goes through the module's `UDP SERVICE` sockets, which
   `hame_at` passes through.
2. **Multiple MQTT client indices.** Venus and Jupiter pass the client index
   as `%d`. `hame_at` keeps one session; whether any firmware opens a second
   client concurrently is unknown.
3. **Hardware access per family:** where the FC41D sits, whether it is
   flashable, and which UART pins it uses.
4. **CT002/CT003 certificates.** These expect factory certificates in the
   module. With none reported they upload them from their own SPI flash (seen
   in marsemu); unverified on hardware.
5. **Jupiter Plus (JPLS) and HMI microinverters** use the FC41D like the other
   families (seen in marsemu). Images without FC41D commands are those of
   other controllers in the same device, such as the MPPT.

## 6. Research

### 6.1 Installing without opening the case

Two of the module's own commands write its flash; only one is signed.

- **`AT+QWLANOTA=<url>`** downloads an `.rbl` over HTTP(S) and stages it.
  **202409** stages any image with no signature check. **202512** (the Venus
  `A05M02_HM` build and the B2500 `A04M02_HM_BETA20251204` build) adds
  `ql_secfota_verify_signature`: the file must carry the `QLSECFOTA!!!` magic
  and an ECDSA-P384/SHA-384 signature over a built-in public key, or it is
  refused (`FOTA Signature verification failed`) and nothing is staged
  (sphings79, `VNSD_FC41D_Update_and_SoftAP.md`). Confirmed by running the real
  202512 B2500 image in marsemu: a plain unsigned `.rbl` over `QWLANOTA` is
  rejected with `ERROR` and not staged.
- **`AT+QFOTA`** pushes an image over the UART in chunks, with **no signature
  check on either build** — its `ota/init` / `ota/write` / `ota/done` handler
  is the generic Quectel one, unchanged from 202409. It is the unsigned way
  onto a signed module.

The BLE `0x24` "upload fc41d fw" (noone2k wiki, firmware ≥ 134) makes the MCU
send `AT+QWLANOTA=<url>` for a phone-supplied URL — the signed path, so no help
on 202512. **The stock B2500 MCU only ever issues `QWLANOTA`; its image has no
`QFOTA` string.** So `QFOTA` is reachable only over a wired UART to the module,
or from modified MCU firmware. (The stock MCU copies the phone's Wi-Fi SSID into
`AT+QSTAAPINFODEF=` without stripping CRLF — verified in marsemu — so a BLE
client in range can inject extra AT lines; that is enough for the text `QFOTA`
commands, but not for the binary `ota/write` payload, which the SSID copy
truncates at the first NUL.)

**The `AT+QFOTA` sequence**, captured from the real 202512 B2500 image in
marsemu. Requests end in `\r\n`; the answers carry no leading CRLF. The payload
is the whole `.ota.rbl` package — the same file `QWLANOTA` downloads — written
straight through in order, `N` = 1..3072 bytes per chunk, the last chunk the
remainder:

```
AT+QFOTA="ota/init"        ->  OK\r\n
AT+QFOTA="ota/write",<N>   ->  >\r\n        then send exactly N raw bytes:
<N bytes>                  ->  \r\nOK\r\n
   … repeat ota/write for every chunk, in order …
AT+QFOTA="ota/done"        ->  OK\r\n+QFOTASTA:reboot\r\n   then the module reboots: \r\nready\r\n
AT+QFOTA="ota/state"       ->  +QFOTASTA:<none|init|write|ready|reboot|timeout>
```

- On `ota/done` the module reboots and its bootloader unpacks the staged
  package: it checks the RBL header and body CRC and AES-decrypts with Beken's
  default key (which a LibreTiny `.ota.rbl` uses), but checks no signature.
- The session has a watchdog: send each chunk's data promptly after the `>`, or
  it aborts with `+QFOTASTA:timeout`.
- Verified end to end in marsemu: streaming an unsigned 202409 `.rbl` into a
  module running the 202512 image flips `AT+QVERSION` from
  `…A04M02_HM_BETA20251204.bin_202512040635` to `…A04M02_HM.bin_202409090159` —
  the unsigned image installs and boots.
- A failed boot means a wired recovery. This is unverified on real hardware;
  don't drive a real module's OTA without a full flash backup first.

### 6.2 Deeper access

The module's only certain link is the MCU's USART1. Ways to get more out of
it, by risk:

1. **Everything the firmware already accepts (no risk).** Hidden or
   undocumented commands on the channels the module carries:
   - `cd=` codes (HMJ `cd=206` calibration, `cd=221` settings, `cd=222` CT
     state; a B2500 register dump `a0=..af=,b0=..`);
   - BLE command ids, esphome-b2500's `0x01` debug mode, and `ff06` (`AA`
     frames);
   - Venus: MQTT "Get INV DEBUG info" (work mode, power limits, allow flags,
     error state), `debug_mode=1`, factory-test flags, and the
     `…/device/%s/debug/ctrl` topic.

   Find the dispatch tables by running each image in marsemu (statically, or
   by sweeping every command id, which is safe in emulation). Settings that
   are Modbus-only on Venus may have BLE/MQTT setters too ("[BLE] Set eps
   enable", "[MQTT] Generator enable", "Set local api port"…).
2. **A raw console in Home Assistant.** Actions to inject any `cd=` command
   or BLE frame (`hame_at` has them) plus a stream of all the MCU's traffic.
3. **Be the cloud.** Device-config answers steer the device: `getDeviceFire`
   output limits, schedules and policies, `getDevicesApply`, SOC. Mind
   regulatory limits (800 W).
4. **Be the meter.** The battery polls its CT002/Shelly through the module's
   sockets; the module could answer those polls itself with values from Home
   Assistant (AstraMeter's CT002/Shelly emulation is already C++).
5. **The MCU's ROM bootloader over the same UART.** The N32G45x ROM ISP loader
   uses USART1, which the FC41D is wired to.
   - **Entry** needs BOOT0 or a software jump. Old-layout B2500 builds jump to
     the ROM bootloader when bit 6 of byte 0x12 of their settings record is
     set, or when the settings page is erased (HMB). If any command sets it,
     the module could read and write the MCU flash entirely in software.
   - **Read protection (RDP)** is unknown. L1 blocks reads but allows erase
     and programming.
   - **Recovery** from a bad flash needs BOOT0/SWD, i.e. opening the case.
6. **Modified MCU firmware through the normal OTA path** (`allow_mcu_ota`).
   Same payoff and risk as 5.
7. **Module GPIOs.** Hame's `AT+HMIOPEN` lets a TCP peer drive FC41D GPIO
   6/7. The wiring is unknown; if those pins reach the MCU's BOOT0/NRST,
   ESPHome can drive them directly.
8. **Spare FC41D pins (small hardware mods):**
   - **MCU debug console:** one wire from the MCU's log TX to the FC41D's free
     UART2 RX would stream the console to Home Assistant.
   - **SWD through the module:** wired to three spare FC41D GPIOs, the module
     could bit-bang SWD: read live RAM, halt and inspect the MCU, back up and
     restore its flash. RDP L1 blocks flash access over SWD; whether RAM stays
     readable needs checking.

## 7. Open questions

1. Is there a physically safe way to reach the FC41D's UART and CEN without
   desoldering? Does the daughterboard unplug? Are pads 19/20 (main UART), 9
   (CEN) and 25/26 (debug UART) reachable?
2. Is `U1RX/U1TX` on the board the MCU↔FC41D link or a separate service port?
3. How does the MCU detect that the module died or rebooted (`ready` banner?
   periodic `AT`?), and what timeouts does it use?
4. Does the MCU require the `QVERSION` string to match something, e.g. for a
   module OTA decision?
5. Which MAC does the MCU use as device id: `QBLEADDR?`, or the Wi-Fi MAC?
6. Does the HMJ (B2500-D, GD32/STM32-class MCU) have the same board layout and
   FC41D access as the N32G452 boards? Does its BLE channel carry binary
   `0x73` frames like v1/v2, or `cd=` text?
7. Does v1 (HMB) behave differently enough (no sockets, older MQTT) to need
   its own handling?
8. Does the MCU ever reset the module itself (it has `AT+QRST`; does it also
   toggle CEN)?
## 8. Safety and legal

- **The board sits on a ~51 V LiFePO₄ pack.** `P-` is pack negative.
  - Use an **isolated** USB-UART, or a battery-powered laptop, so that no
    earth/ground loop runs through the PC.
  - Disconnect PV and the inverter outputs.
  - Never short `P-` to anything else.
  - Expect the board to stay powered while the pack is connected.
- Flashing the module can't damage the BMS directly. A module that never
  answers may make the MCU retry and reset forever, but should not stop
  battery protection, which is in the AFE and the MCU. This is unverified on
  hardware.
- Back up the stock module before flashing. The dump holds the module's MAC
  and RF calibration, so one unit's dump is not a restore image for another.
- Reverse engineering for interoperability is permitted under EU Directive
  2009/24/EC Art. 6 (as cited by hame-relay and Rippleon). Don't redistribute
  Hame's firmware, module dumps, certificates or keys: MCU images embed the
  cloud TLS client key.
- Opening the battery likely voids its warranty.
