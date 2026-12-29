# marsmod

ESPHome firmware for the Wi-Fi module inside Marstek (Hame) devices.

Marstek batteries talk to the cloud and the Marstek app through a Quectel
FC41D Wi-Fi/BLE module (a Beken BK7231N) that the device's main MCU drives
over AT commands. marsmod replaces the module's firmware with ESPHome. The
module then answers the MCU like the stock firmware, and the device shows up
in Home Assistant directly. You don't need an ESP32, a broker or a cloud
account.

**Status: experimental.** Tested on the FC41D-TE-B eval kit, against a battery
simulator, and against the devices' real MCU firmware in
[marsemu](https://github.com/tomquist/marsemu). One physical B2500 (HMA-1)
[booted marsmod after an OTA install](#flashing-over-the-air-experimental)
and answered the ESPHome API. This did not verify Bluetooth, battery telemetry
or long-term operation. One image is for all devices with an FC41D: it detects
which one it is in.

> [!WARNING]
> marsmod is an independent project, not affiliated with or endorsed by
> Marstek, Hame, Quectel or Beken. Wired flashing or recovery may require
> opening the battery, which likely voids its warranty. The board sits on a
> ~51 V battery pack. Back up the stock module first. See
> [Safety and legal](docs/design.md#8-safety-and-legal).

## What it does

- **Answers the battery's MCU like the stock module.** That covers system,
  Wi-Fi, BLE, MQTT, certificate upload, HTTP and TCP/UDP socket commands,
  including the CT and Shelly meter path.
- **Keeps the Marstek app working.** The app's Bluetooth service stays as it
  is. With cloud access on, the battery's MQTT session is forwarded to the
  Hame cloud over TLS, using the broker and client certificate the battery
  uploads.
- **Shows the device in Home Assistant.** The module finds out which device it
  is in and shows what that model and firmware report: state of charge, power,
  temperatures, energy counters, CT readings, and the settings, including the
  schedule. See [Supported devices](#supported-devices).
- **Can run without the cloud.** Cloud access is a switch. Off, the module
  answers everything locally, the way
  [Marsrelay](https://github.com/tomquist/marsrelay) does.

## How it works

The battery's MCU still thinks it's talking to the stock module. Everything
else hangs off that conversation:

```mermaid
flowchart LR
  subgraph battery["Marstek battery"]
    MCU["Device MCU<br/>stock firmware"]
  end
  subgraph module["FC41D module, running marsmod"]
    AT["<b>hame_at</b><br/>AT firmware emulator"]
    BLE["<b>bk72xx_ble_server</b><br/>Bluetooth service"]
    LINK["Cloud link<br/>MQTT over TLS"]
    NET["HTTP and sockets<br/>forwarded or answered locally"]
    DEV["<b>hame_auto</b><br/>device tables: keys to entities"]
  end
  MCU <-->|"UART: AT commands"| AT
  App["Marstek app"] <-->|Bluetooth| BLE
  BLE <-->|"app commands, replies"| AT
  AT <--> LINK <--> Cloud["Hame cloud"]
  Cloud <-.->|internet| AppC["Marstek app, remote"]
  AT <--> NET <--> EXT["Hame HTTP API,<br/>CT and Shelly meters"]
  AT -->|"status the MCU publishes"| DEV
  DEV -->|"polls and commands"| AT
  DEV <-->|"ESPHome API"| HA["Home Assistant"]
```

- **hame_at** reads the MCU's AT commands from the UART and answers them the
  way the stock firmware does. When the MCU opens its MQTT session, the
  session goes to the Hame cloud (cloud access on) or is answered on the
  module (off). The same holds for its HTTP requests; see
  [Cloud access](#cloud-access).
- **hame_auto** sees every status message the MCU publishes. It also sends
  its own polls and commands, which reach the MCU as if they came from the
  cloud. Its device tables say which keys become which entities.
  **hame_device** does the same for a device described in YAML.
- **The Marstek app over Bluetooth** talks to the MCU through the module, as
  with the stock firmware. The MCU answers those commands over Bluetooth
  only, so marsmod polls again after the app changes something.

A poll, a setting from Home Assistant, and a change in the app:

```mermaid
sequenceDiagram
  participant HA as Home Assistant
  participant D as hame_auto
  participant A as hame_at
  participant M as Device MCU
  participant C as Hame cloud
  participant P as Marstek app (Bluetooth)

  Note over D: every 60 s
  D->>A: poll "cd=1"
  A->>M: MQTT message (+QMTRECV)
  M->>A: status (AT+QMTPUB) "pe=87,kn=…"
  A->>C: forwarded, if cloud access is on
  A->>D: status
  D->>HA: entity states

  HA->>D: Charging Mode = 1
  D->>A: "cd=17,md=1"
  A->>M: MQTT message (+QMTRECV)
  Note over D: poll again 1.5 s later

  P->>A: Bluetooth write (a setting)
  A->>M: raw bytes over the UART (as the stock module does)
  M-->>P: reply over Bluetooth only
  Note over D: no status message, so poll 2 s later
```

## Layout

| Path | What it is |
|---|---|
| `components/hame_at` | The AT firmware emulator, with cloud forwarding |
| `components/hame_auto` | All Marstek devices as compact tables (`families/`), and their detection |
| `components/hame_device` | A Marstek device described in YAML: status keys to entities, commands from templates |
| `components/bk72xx_ble_server` | BLE GATT server (peripheral) for the BK7231N |
| `devices/` | The B2500 v2 as a YAML profile for `hame_device` |
| `examples/marsmod.yaml` | The firmware: one image for all devices, no settings |
| `examples/marsmod-module.yaml` | The same for one device: original Bluetooth address, Wi-Fi, passwords |
| `examples/b2500-module.yaml` | A B2500 v2's firmware with the YAML profile, to build your own on |
| `examples/ble-spike.yaml` | BLE test for the eval kit |
| `tools/` | Bench tools: module probe, battery simulator, BLE checks, profile generator |
| `tests/` | Host tests for the emulator, the cloud link and the message parser |
| `docs/design.md` | Design notes and research: what the MCU expects, captures from a stock module, open questions |

## Using it

- `examples/marsmod.yaml` builds one image for all devices. It needs no
  settings: set up the Wi-Fi in the Marstek app as with the stock module, over
  Bluetooth, then add the device in Home Assistant. It has no passwords:
  whoever is on your network can control the device and install firmware, and
  whoever is in Bluetooth range can move it to a network of their own.
- `examples/marsmod-module.yaml` is the same for one device, with the stock
  module's Bluetooth address, your Wi-Fi and passwords. Prefer it when you
  can: the device derives its identity from that address, so it stays the same
  device in the Marstek app.

Its `secrets.yaml` needs `wifi_ssid`, `wifi_password` and `ota_password`.
Anyone who reaches the ESPHome API can change the device's settings. API
encryption protects it on your network as well, but costs 44 KB of flash. That
only fits with one device family:

```yaml
api:
  encryption:
    key: !secret api_key
hame_auto:
  families: [venus]
```

In your own config, take the components from GitHub instead of the checkout:

```yaml
external_components:
  - source: github://tomquist/marsmod@main
    components: [hame_at, hame_auto, bk72xx_ble_server]

hame_auto:
  model:
    name: Model
```

The rest of the example config sets up the board (`bk72xx`,
`generic-bk7231n-qfn32`), the UART to the MCU, the BLE server and the
`hame_at` component.

### Wi-Fi over Bluetooth

There is no access point. The device passes the network that the app sends over
Bluetooth on to the module, which joins it and keeps it, also through updates.
If your YAML has a network, change it there too: an update with a changed config
or another ESPHome version goes back to that one.
Instead of the app you can use `tools/fc41d-ble-flasher.html` (step 4). To
change the network, do the same again. If the new one does not work, enter the
right one; Bluetooth stays available.

- The device has to be running, since the network comes through it. For a module
  on the bench, add `ap:` to `wifi:` and `captive_portal:` (36 KB of flash).
- A network is only taken while a phone is connected over Bluetooth. Some
  devices come with a test network of their maker's.
- When the module alone restarts, Bluetooth can take 45 seconds to come back.

### Bluetooth only after a start

Bluetooth has no password, just as with the stock module: anyone in range can
control the device and move it to another network. If you do not use the app over
Bluetooth, turn off the **Bluetooth** switch in Home Assistant. Then it is only
on

- for two minutes (`ble_window`) after the device or the module starts, or the
  last phone disconnects, so to use the app switch the device off and on. After
  a restart of the module alone, the two minutes can start 45 seconds later.
- as long as no Wi-Fi is set up.

A phone that is connected when you turn the switch off is disconnected. If the
Wi-Fi is set up but gone, e.g. after a new router, a start is the way in, too.

### `hame_at` options

| Option | Default | What it does |
|---|---|---|
| `ble_mac` | Wi-Fi MAC + 1 | The module's BLE address. The MCU builds the device's identity from it, so copy it from the stock module (its config sector, or a UART capture). |
| `module_version` | `FC41DAAR18A04M02_HM.bin_202409090159` | What `AT+QVERSION` answers. The MCU reports the part after `_` to the cloud. |
| `cloud` | `true` | Cloud access master switch (also a switch in Home Assistant). |
| `cloud_access` | see below | Per kind of traffic: passed through or answered locally. |
| `allow_mcu_ota` | `false` | Let the battery download its own firmware updates. |
| `fast_tls` | `true` | Builds mbedTLS's bignum code in ARM mode: TLS handshakes about twice as fast (5.7 s instead of 11 s to Hame's AWS endpoint), for about 3 KB of flash. |
| `ble_window` | `2min` | How long Bluetooth stays on after a start if the `bluetooth` switch is off (30 s to 24 h). |
| `time_id`, `ble_server_id` | | The clock for local time answers, and the BLE server for the app. |
| `on_mcu_publish`, `on_ble_notify` | | Triggers: everything the MCU publishes over MQTT, and every BLE notification it sends. |

## Home Assistant entities

A device's MQTT topics contain its type, such as `HMG-50`. `hame_auto` looks
that up in its tables, asks for the status with that model's requests, and
learns which values this device reports. ESPHome needs to know its entities
when it starts, so the module saves what it learned and **restarts once** to
show them, about ten seconds after the device first connected. While a phone is
connected over Bluetooth, it waits for up to three minutes. It restarts
again when it is put into another device or the device's firmware is updated,
and at most ten minutes after the device started to report something new, such
as a meter.

| Option | Default | What it does |
|---|---|---|
| `model` | | A text sensor with the detected device. |
| `extras` | none | Optional readings, each group with its own request every minute. |
| `type` | detected | The device's type, to skip the detection. |
| `families` | all | Which device families to build in: `b2500`, `venus`, `venus_mini`, `jupiter`, `inverter`, `meters`. |

### Supported devices

| Family | Types in the topic | `extras` |
|---|---|---|
| B2500 v1 | `HMB` | `cells`, `calibration` |
| B2500 v2/v3 | `HMA`, `HMF`, `HMK`, `HMJ` | `cells`, `calibration`, `electrical` |
| Venus C/E, Venus E 3.0, Venus A, Venus D | `HMG`, `VNSE3`, `VNSA`, `VEPRO`, `VNSD` | `bms`; `packs` (A and D) |
| Venus E Mini | `VNSEMINI` | |
| Jupiter, Jupiter Plus | `HMN`, `HMM`, `JPLS` | `bms` |
| Micro inverter | `HMI` | |
| Smart meters CT002, CT002-CN, TPM2-100CT | `HME-2`, `HME-4`, `TPM`, `TPM2` | |
| Smart meter readers CT003, SMR | `HME-3`, `HME-5`, `SMR` | |

A device of a type that is not listed still works with the app and the cloud.
It only has no entities; the log then names the type.

What a device does not report cannot be read back, such as the Meter MAC and,
on some models, the Meter Type. The module keeps these until it restarts. Set
the MAC first: it is sent together with the type.

Entities, field meanings and commands follow
[hm2mqtt](https://github.com/tomquist/hm2mqtt). The B2500's entities have the
names of the YAML profile.

### Adding or changing a device in the tables

The devices are described in `components/hame_auto/families/`, one file per
family, in a small Python notation that `table.py` explains:

```python
V2 = Family("B2500 v2/v3", types=["HMA", "HMF", "HMK", "HMJ"], version="vv")
data = V2.message("data", poll="cd=1", requires=["pe", "kn", "do"])
data.sensor("Battery Percentage", val("pe", rng(0, 100)), unit="%")
data.select("Charging Mode", val("cs", codes({"0": "Simultaneous", "1": "Charge First"})),
            "cd=17,md={value}")
diagnosis = V2.message("ct_diagnosis", poll="cd=28", when=["HMJ:v>=102"], requires=["seq_s"])
```

ESPHome packs them into flash tables when it builds the firmware, a few bytes
per entity plus its name. That is how all devices fit where the B2500 alone
took as much with generated code (about 550 bytes per entity).

## Devices in YAML

`hame_device` describes a device in YAML instead. `examples/b2500-module.yaml`
uses it with these B2500 v2 profiles:

| Profile | Adds | Request |
|---|---|---|
| `devices/b2500-v2.yaml` | status, settings, schedule, CT diagnosis | `cd=01` every 60 s, `cd=28` every 5 min. The settings need firmware HMJ 110, others 215; `hame_auto` also knows the older codes. |
| `devices/b2500-v2-electrical.yaml` | input, output and battery voltages and currents | `cd=16` every 60 s |
| `devices/b2500-v2-cells.yaml` | cell voltages per pack, min/max/average/spread | `cd=13` every 60 s |

Use these profiles on a B2500 only. On a Venus, `cd=28` restarts the battery's
controller, with the original module as well.

The two add-ons are off by default. Each costs about 5 KB of RAM, which the
TLS connection to the cloud needs. The profiles are generated by
`tools/gen_b2500_profiles.py`, so edit that, not the YAML.

### Writing a profile

A profile is an ESPHome package that extends a hub you define. Keep the list
form (`- id:`), because `!extend` needs it:

```yaml
hame_device:
  - id: battery
    hame_at_id: module   # the transport; others can feed the hub too

packages:
  b2500: !include {file: ../devices/b2500-v2.yaml, vars: {device: battery}}
```

The profile declares the device's message types, each recognised by its keys
and with its poll request, and maps keys to entities:

```yaml
hame_device:
  - id: !extend ${device}
    messages:
      - name: runtime
        required_keys: [pe, kn, do]   # a message with all of these is "runtime"
        poll: "cd=1"
        interval: 60s

sensor:
  - platform: hame_device
    hame_device_id: ${device}
    name: Battery Percentage
    key: pe
    valid_min: 0          # values outside are dropped (no-reading sentinels)
    valid_max: 100
    unit_of_measurement: "%"

select:
  - platform: hame_device
    hame_device_id: ${device}
    name: Charging Mode
    key: cs
    command: "cd=17,md={value}"
    options: {"0": Simultaneous, "1": Fully Charge Then Discharge}
```

The entity platforms:
- `sensor`: one key, a bit range, or several keys combined as
  sum/min/max/average/spread; `multiply`, and `monotonic` for daily counters.
- `binary_sensor`: `bit` or `on_values`.
- `text_sensor`: `map`, `default`, `time`.
- `number`, `select`, `button`.
- `switch`: `command`, or `command_on`/`command_off`.
- `text`: `time` for schedule times.

`message:` binds an entity to a message type (default: the first), because
devices reuse keys across types.

Command templates:
- `{value}` is the new value.
- `{key}` is the device's current value of a key, so a setting can resend the
  others, like the schedule.
- `{key|default}` is the same with a fallback.
- `[...]` is an optional section, left out when a key in it is unknown.

`hame_device.send_command` and `hame_device.poll` are available as actions,
and `on_message`/`on_command` as triggers.

To save RAM the hub remembers only the keys that command templates read. A
command built in a lambda, or a lambda that calls `get()`, needs its keys
listed in `keep_keys:` (or `keep_all_keys: true`).

Changes made in the app over Bluetooth reach the device without an MQTT
message, so the entities would stay stale until the next poll. With
`ble_refresh:` the hub polls once the phone's writes have settled. Writes
that only read are listed under `ignore:` as byte prefixes, `..` for any
byte. The B2500 profile sets this up:

```yaml
hame_device:
  - id: !extend ${device}
    ble_refresh:
      delay: 2s                          # after the last write
      ignore: ["73..2303", "73..2304"]   # the app's status queries
```

## Cloud access

The battery's traffic to the Hame cloud can be passed through or answered on
the module itself.

- **Master switch.** `cloud:` turns all cloud access on or off. Off means
  everything is answered on the module, and the Marstek app then works only
  over Bluetooth.
- **Per kind of traffic.** While cloud access is on, `cloud_access:` decides
  for each kind of traffic:

| Key | Covers | Default |
|---|---|---|
| `mqtt` | the battery's broker session: app control, cloud data | `forward` |
| `time` | the battery's clock request | `auto` |
| `device_config` | output limits, SOC, schedules, weather | `auto` |
| `reports` | statistics and error uploads | `forward` |

- **Modes.** `forward` passes the traffic through. `local` answers on the
  module. `auto` passes through, but answers locally when the cloud fails or
  hasn't answered within 3 s (HTTP only).
- **Not covered by these settings:**
  - Requests to devices on your network (CT, P1 and Shelly meters) always go
    out.
  - Battery firmware downloads are blocked unless `allow_mcu_ota: true`.
  - The battery's request to update the module itself (`AT+QWLANOTA`) is
    always refused, so the cloud can't replace marsmod.

## Bench testing on the eval kit

On the FC41D-TE-B:
- **J201 (M_UART_USB)** is the module's main UART: the battery MCU's side,
  also used for flashing.
- **J202 (DEBUG_USB)** is the debug UART, with the ESPHome logs.

On macOS the ports are `/dev/cu.usbserial-…`, on Linux `/dev/ttyUSB<n>`;
`python3 tools/fc41d_probe.py --list` shows them. `ltchiptool` flashes only
the app partition from the UF2, so the module's bootloader stays, and
`ltchiptool flash write fc41d-stock.bin` restores the full backup.

1. Back up the stock firmware. Start the command, then press SW301 when it
   waits for the chip:

   ```bash
   ltchiptool flash read bk7231n fc41d-stock.bin
   ```

2. Create `examples/secrets.yaml` with `wifi_ssid`, `wifi_password`,
   and `ota_password`, then build and flash:

   ```bash
   esphome compile examples/marsmod-module.yaml
   ```

   ```bash
   ltchiptool flash write examples/.esphome/build/marsmod-module/.pioenvs/marsmod-module/firmware.uf2
   ```

3. Play the battery on J201. Either:
   - **The simulator** answers the profile's requests and applies its
     settings commands like a B2500, so every control can be tried from Home
     Assistant:

     ```bash
     python3 tools/fc41d_mcu_sim.py /dev/cu.usbserial-XXXX
     ```

     Add `--broker host:8883 --ca ca.pem --cert client.pem --key client.key`
     to test cloud forwarding against your own TLS broker.
   - **The real battery firmware,** run in marsemu with the eval kit as its
     Wi-Fi module:

     ```bash
     marsemu b2500 FIRMWARE.bin --realtime --at --module-serial /dev/cu.usbserial-XXXX --state-dir state/b2500
     ```

     `--state-dir` keeps the battery's flash between runs, including the
     device ID the Marstek app assigns when you add the device.

### Tools

| Tool | What it does |
|---|---|
| `tools/fc41d_probe.py` | Runs the battery's AT command set against a module, stock or marsmod, and records the answers. `--ble` also tests the BLE path from this computer. |
| `tools/fc41d_mcu_sim.py` | Plays a B2500's MCU on the module's UART. |
| `tools/ble_spike_check.py` | Checks `examples/ble-spike.yaml` over Bluetooth: echo, timing, reconnects. |
| `tools/b2500_ble_cmd.py` | Sends one B2500 BLE command, as the app does, and prints the replies. |
| `tools/fc41d_ota_monitor.py` | Starts a B2500 FC41D update over BLE, serves the image, and checks the result. |
| `tools/gen_b2500_profiles.py` | Generates `devices/b2500-v2*.yaml`. |
| `tools/fc41d-ble-flasher.html` | A Web Bluetooth page that flashes marsmod onto a stock B2500 module over the air (experimental; see below). |

The BLE tools need `bleak`; the probe and the simulator need `pyserial`.

## On a battery

### Flashing over the air (experimental)

> [!WARNING]
> **An OTA failure can brick the FC41D and take the battery's Wi-Fi and
> Bluetooth offline.** This is not a vendor-supported marsmod install method.
> Do not start without a verified stock flash backup **from this exact
> module** and a [wired UART recovery plan](docs/design.md#8-safety-and-legal).
> Keep the battery powered during the download, flash and reboot. A timeout
> or Bluetooth disconnect doesn't tell you whether flashing has stopped.

This updates **only the FC41D Wi-Fi/BLE module**, not the battery MCU.
The hardware test used one **B2500 HMA-1, MCU V226.5, stock FC41D
`202409090159`**. We used the Python updater with a locally built `.ota.rbl`.
The ESPHome API confirmed the exact build after reboot. This test did not
cover the browser flasher, the prebuilt release image, or other devices.

#### Prepare the module and image

- Check the **FC41D firmware version** separately from the MCU version.
  If the FC41D reports `202310231502`, see the stock update step below.
  Do not downgrade a newer release or change a signed package to try this.
- Put the battery and host on a trusted, isolated LAN. The tested download
  used **plain HTTP**. If the build embeds Wi-Fi credentials, use temporary
  ones. Serve only the image, never the source tree, secrets or flash dumps.
- To keep the battery's identity, build a per-device image using its original
  **BLE MAC, not the Wi-Fi MAC**. See `examples/marsmod-module.yaml`, or
  `examples/b2500-module.yaml` for the B2500 YAML profile used in the test.
  On the tested HMA-1, the device-info response to BLE command `0x04`
  (payload `01`) includes the BLE address in `mac=`. Use the build's
  `.ota.rbl`, not `firmware.uf2` or an MCU image.
- If a [release](https://github.com/tomquist/marsmod/releases) includes
  `marsmod.ota.rbl`, you can use that generic image. Otherwise, build your
  own image. For a generic build, run `esphome compile examples/marsmod.yaml`.
  The generic image may appear as a new device in the Marstek app. Its
  ESPHome API and OTA have no passwords; keep it on an isolated network.

#### Install with the Python updater

Close the Marstek app and disconnect other BLE clients. Set `MODULE_IP` to
the module's current Wi-Fi IPv4 address from your router's DHCP list. Allow
that address to reach TCP port `8080` on the host. The server serves only the
selected image and only to `MODULE_IP`.

From the repository root, install the updater dependencies:

```bash
python3 -m pip install bleak aioesphomeapi
```

**Optional stock update:** Skip this step if the module reports `202409090159`.
The hardware test started on `202310231502`. Use this step only if Marstek
offers `202409090159` for your device. Save the [Marstek stock OTA image](https://static-eu.marstekenergy.com/uploads/ota/20250211/20250211163732a201f9183.rbl)
as `fc41d-202409090159.rbl`. The updater checks its SHA-256 against the known
stock image before it sends a BLE request.

```bash
python3 tools/fc41d_ota_monitor.py fc41d-202409090159.rbl \
  --serve-to "$MODULE_IP" --trigger --timeout 360
```

Select the battery and type `UPDATE 202409090159` at the prompt. Wait for
`Confirmed FC41D version change`. Check `MODULE_IP` again after the reboot.

**Install marsmod:** Set `ble_mac` in your per-device config to the stock
BLE address. Set `wifi_ssid`, `wifi_password`, and `ota_password` in the
ignored `examples/secrets.yaml` for the B2500 example. Build from the
repository root and keep `raw_firmware.bin` beside the `.ota.rbl`.

```bash
esphome compile examples/b2500-module.yaml
python3 tools/fc41d_ota_monitor.py \
  examples/.esphome/build/b2500-module/.pioenvs/b2500-module/image_bk7231n_app.ota.rbl \
  --serve-to "$MODULE_IP" --marsmod --trigger --timeout 360
```

Select the battery. Type `UPDATE marsmod` only if the updater shows the
correct model and stock FC41D `202409090159`. Wait for
`ESPHome API confirmed the running build` (exit `0`). If the updater exits
`2`, it sent the image but did not verify the build. Keep the module powered
and check its current IP and API before you consider another update.
Set `ESPHOME_API_KEY` in the environment if the API uses encryption.

#### Alternative: browser flasher

1. Close the Marstek app and disconnect other BLE clients. Open
   [`fc41d-ble-flasher.html`](tools/fc41d-ble-flasher.html) in desktop Chrome
   or Edge from `https://` or `http://localhost`, not `file://`. To serve the
   page locally from the repo root:

   ```bash
   python3 -m http.server 8000 --bind 127.0.0.1 --directory tools
   ```

   Open `http://localhost:8000/fc41d-ble-flasher.html`. Select **Connect to
   battery**, then **Read module info**, and check that it's the intended
   battery on stock FC41D `202409090159`.
2. The firmware URL must be reachable **from the battery**, not just the
   browser. The prefilled release URL needs a published asset and HTTPS
   redirect support. To serve a local image, copy only the `.ota.rbl` into
   a dedicated directory and use your host's LAN address in place of
   `HOST_LAN_IP`:

   ```bash
   python3 -m http.server 8080 --bind HOST_LAN_IP --directory /path/to/ota-image-only
   ```

   On the tested unit the stock updater used the form
   `http://HOST_LAN_IP/image.ota.rbl,8080` for port `8080`. Use your file name
   in place of `image.ota.rbl` and allow the module's Wi-Fi address through
   the firewall to that port.
3. Check the URL and image, acknowledge the risk, then select **Flash FC41D**
   once. Keep the server running and the module powered. If the HTTP server
   sees no request, check the router's DHCP list, the server's listen address
   and the firewall before trying again. In the hardware test, the MCU
   accepted the request even when the server was configured for the wrong
   client IP.

#### Verify the installation

**A BLE acknowledgement or a complete HTTP response is not proof of
installation.** Wait for the module to come back on Wi-Fi. Connect to its
native ESPHome API on TCP `6053`. For a custom build, check that the running
build's compilation time matches the image you served. A BLE version of
`202409090159` cannot distinguish stock from marsmod.

If the module doesn't appear in Home Assistant, check the router for its
current IP and add the **ESPHome** integration manually. MQTT isn't needed.
If you used the generic image and it needs Wi-Fi provisioning, reconnect over
BLE and use **Set up Wi-Fi** in the flasher or the Marstek app. Check battery
readings and Bluetooth separately before relying on them.

Once marsmod is running, use **normal ESPHome OTA** for subsequent builds.
marsmod refuses the stock FC41D update command.

## Known limits

- **Flash.** `examples/marsmod.yaml` uses about 88% of the app partition
  (1058 KB). An update must also fit the 664 KB (679,936 bytes) download
  partition in its packed form (`.ota.rbl`). The build fails if it does not,
  since the module could then never be updated over the air again. To make
  room:
  - `families:` on `hame_auto` leaves out the devices you do not have.
  - `fast_tls: false` on `hame_at` saves 3 KB. TLS handshakes then take
    about twice as long: 11 s instead of 5.7 s to Hame's AWS endpoint.
- **RAM.** On the eval kit about 50 KB of heap stay free with BLE and the API.
  With the battery's cloud session open over TLS it's about 33 KB, falling to
  13–16 KB during the handshake.
- **B2500 YAML profile gaps.** Not ported from hm2mqtt yet:
  - the meter type/MAC setting and the time zone;
  - the "use flash commands" switch (the non-flash command codes are used);
  - hiding the pass-through sensors on the HMJ;
  - the firmware-version checks for surplus feed-in and the CT phase.
- **TLS to the cloud.** `hame_at` runs mbedTLS itself (the SDK's 2.6) and
  enables ECDHE-RSA, AES-GCM and SNI, which the SDK leaves off. The SDK's
  config still limits it to RSA keys up to 3072 bits, with no ECDSA. That's
  enough for Hame's AWS endpoint (Amazon Root CA 1, RSA 2048), but not for
  chains such as Let's Encrypt's ISRG Root X1 (RSA 4096).
  - **Tested** against broker.emqx.io:8883 and, with the HMA V232 firmware's
    client certificate, against Hame's AWS endpoint.
  - **With a client certificate** the handshake needs about 30 KB of heap
    and takes 5.7 s, nearly all of it the RSA signature (11 s without
    `fast_tls`).
- **Battery firmware updates** are blocked unless `allow_mcu_ota: true`.
- **Wi-Fi names** with a comma or a quote do not get through over Bluetooth.
  Put those in the YAML.

## Development

```bash
pip install esphome pytest
pytest -q tests
esphome compile examples/marsmod.yaml
```

The tests build the emulator, the cloud link, the message parser and the
device tables with the
host's `g++` and run them; no device needed.

## Related projects

- [hm2mqtt](https://github.com/tomquist/hm2mqtt): the Marstek devices' MQTT
  protocol, which the device profiles follow.
- [marsemu](https://github.com/tomquist/marsemu): runs the original Marstek
  firmware in an emulator, with a real module on its UART if you like.
- [hame-relay](https://github.com/tomquist/hame-relay) and
  [Marsrelay](https://github.com/tomquist/marsrelay): relay or answer the
  Hame cloud without replacing the module.
- [esphome-b2500](https://github.com/tomquist/esphome-b2500): ESPHome on an
  external ESP32 talking to the B2500 over BLE, where marsmod started.

## License

MIT, see [LICENSE](LICENSE). Marstek, Hame, Quectel and Beken are trademarks
of their owners and are used here only to describe what the firmware works
with.
