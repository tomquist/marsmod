# marsmod

ESPHome firmware for the Wi-Fi module inside Marstek (Hame) devices.

Marstek batteries talk to the cloud and the Marstek app through a Quectel
FC41D Wi-Fi/BLE module (a Beken BK7231N) that the device's main MCU drives
over AT commands. marsmod replaces the module's firmware with ESPHome. The
module then answers the MCU like the stock firmware, and the device shows up
in Home Assistant directly. You don't need an ESP32, a broker or a cloud
account.

**Status: experimental.** The firmware has been tested on the FC41D-TE-B eval
kit, against a battery simulator and against the real B2500 (HMA V232) MCU
firmware run in [marsemu](https://github.com/tomquist/marsemu). It has not
been tested inside a real battery yet. The B2500 is the first device, and the
components are built for the other Marstek devices too.

> [!WARNING]
> marsmod is an independent project, not affiliated with or endorsed by
> Marstek, Hame, Quectel or Beken. Replacing the module's firmware means
> opening the battery, which likely voids its warranty, and its board sits on
> a ~51 V battery pack. Back up the stock module first. You do all of this at
> your own risk. See [Safety and legal](docs/design.md#8-safety-and-legal).

## What it does

- **Answers the battery's MCU like the stock module.** That covers system,
  Wi-Fi, BLE, MQTT, certificate upload, HTTP and TCP/UDP socket commands,
  including the CT and Shelly meter path.
- **Keeps the Marstek app working.** The app's Bluetooth service stays as it
  is. With cloud access on, the battery's MQTT session is forwarded to the
  Hame cloud over TLS, using the broker and client certificate the battery
  uploads.
- **Shows the battery in Home Assistant.** About 85 entities for the B2500:
  state of charge, PV and output power, temperatures, energy counters, CT
  readings, and every setting, including the five schedule periods.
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
    DEV["<b>hame_device</b><br/>device profile: keys to entities"]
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
- **hame_device** sees every status message the MCU publishes. It also sends
  its own polls and commands, which reach the MCU as if they came from the
  cloud. The device profile (`devices/`) says which keys become which
  entities.
- **The Marstek app over Bluetooth** talks to the MCU through the module, as
  with the stock firmware. The MCU answers those commands over Bluetooth
  only, so marsmod polls again after the app changes something.

A poll, a setting from Home Assistant, and a change in the app:

```mermaid
sequenceDiagram
  participant HA as Home Assistant
  participant D as hame_device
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
  Note over D: no status message, so poll 2 s later (ble_refresh)
```

## Layout

| Path | What it is |
|---|---|
| `components/hame_at` | The AT firmware emulator, with cloud forwarding |
| `components/hame_device` | A Marstek device described in YAML: status keys to entities, commands from templates |
| `components/bk72xx_ble_server` | BLE GATT server (peripheral) for the BK7231N |
| `devices/` | Device profiles (ESPHome packages): the B2500 v2 for now |
| `examples/b2500-module.yaml` | Complete firmware for a B2500's module |
| `examples/ble-spike.yaml` | BLE test for the eval kit |
| `tools/` | Bench tools: module probe, battery simulator, BLE checks, profile generator |
| `tests/` | Host tests for the emulator, the cloud link and the message parser |
| `docs/design.md` | Design notes and research: what the MCU expects, captures from a stock module, open questions |

## Using it

Start from `examples/b2500-module.yaml`. In this repository it uses the
components and profiles from the checkout. In your own config, take them from
GitHub instead:

```yaml
external_components:
  - source: github://tomquist/marsmod@main
    components: [hame_at, hame_device, bk72xx_ble_server]

hame_device:
  - id: battery
    hame_at_id: module

packages:
  b2500:
    url: https://github.com/tomquist/marsmod
    ref: main
    files:
      - path: devices/b2500-v2.yaml
        vars: {device: battery}
```

The rest of the example config sets up the board (`bk72xx`,
`generic-bk7231n-qfn32`), the UART to the MCU, the BLE server and the
`hame_at` component.

Its `secrets.yaml` needs `wifi_ssid`, `wifi_password`, `ota_password` and
`ap_password` (at least 8 characters). Anyone who reaches the ESPHome API can
change the battery's settings; API encryption protects it on your network as
well, but costs 44 KB of flash, so the example leaves it commented out.

### `hame_at` options

| Option | Default | What it does |
|---|---|---|
| `ble_mac` | Wi-Fi MAC | The module's BLE address. The MCU builds the device's identity from it, so copy it from the stock module (its config sector, or a UART capture). |
| `module_version` | `FC41DAAR18A04M02_HM.bin_202409090159` | What `AT+QVERSION` answers. The MCU reports the part after `_` to the cloud. |
| `cloud` | `true` | Cloud access master switch (also a switch in Home Assistant). |
| `cloud_access` | see below | Per kind of traffic: passed through or answered locally. |
| `allow_mcu_ota` | `false` | Let the battery download its own firmware updates. |
| `fast_tls` | `true` | Builds mbedTLS's bignum code in ARM mode: TLS handshakes about twice as fast (5.7 s instead of 11 s to Hame's AWS endpoint), for about 3 KB of flash. |
| `time_id`, `ble_server_id` | | The clock for local time answers, and the BLE server for the app. |
| `on_mcu_publish`, `on_ble_notify` | | Triggers: everything the MCU publishes over MQTT, and every BLE notification it sends. |

## Home Assistant entities

The example defines a `hame_device` hub on the battery's MQTT session and
includes the B2500 v2 profile. That profile adds the battery's message types
and its entities. Field meanings and commands follow
[hm2mqtt](https://github.com/tomquist/hm2mqtt).

| Profile | Adds | Request |
|---|---|---|
| `devices/b2500-v2.yaml` | status, settings, schedule, CT diagnosis | `cd=1` every 60 s, `cd=28` every 5 min |
| `devices/b2500-v2-electrical.yaml` | input, output and battery voltages and currents | `cd=16` every 60 s |
| `devices/b2500-v2-cells.yaml` | cell voltages per pack, min/max/average/spread | `cd=13` every 60 s |

Use these profiles on a B2500 only. On a Venus, `cd=28` restarts the battery's
controller, with the original module as well.

The two add-ons are off by default. Each costs about 5 KB of RAM, which the
TLS connection to the cloud needs. The profiles are generated by
`tools/gen_b2500_profiles.py`, so edit that, not the YAML.

### Adding a device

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
   `ota_password` and `ap_password`, then build and flash:

   ```bash
   esphome compile examples/b2500-module.yaml
   ```

   ```bash
   ltchiptool flash write examples/.esphome/build/b2500-module/.pioenvs/b2500-module/firmware.uf2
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
| `tools/gen_b2500_profiles.py` | Generates `devices/b2500-v2*.yaml`. |
| `tools/fc41d-ble-flasher.html` | A Web Bluetooth page that flashes marsmod onto a stock B2500 module over the air (experimental; see below). |

The BLE tools need `bleak`; the probe and the simulator need `pyserial`.

## On a battery

Not yet. The open steps:

1. Capture the stock module's UART traffic in a battery to confirm the
   response formats.
2. Find a safe way to reach the module.
3. Read the stock module's BLE MAC into `ble_mac`.

`docs/design.md` has what is known so far and the open questions.

### Flashing over the air (experimental)

The stock module accepts an FC41D firmware URL over Bluetooth (B2500 command
`0x24`) and then downloads and reflashes itself — no UART, no opening the
case. `tools/fc41d-ble-flasher.html` is a Web Bluetooth page that drives it:
open it in Chrome or Edge (from `https://` or `http://localhost`), connect to
the battery, and send the firmware URL.

The URL it points at is `examples/b2500-generic.yaml` — a single prebuilt
image that needs no per-unit settings: it takes a stable identity from the
chip (so the battery shows up in the Marstek app as a new device to add once)
and asks for Wi-Fi on a setup access point on first boot. It's published with
each release, and the flasher is prefilled with that URL.

This is **unproven and can brick the module** (recovery then needs a wired
connection inside the battery), and only works while the module runs stock
firmware 202409, which flashes unsigned images. For the best chance of
keeping the battery's original identity and of a working recovery path, use
`b2500-module.yaml` with the stock BLE MAC and a backup instead.

## Known limits

- **Flash.** `examples/b2500-module.yaml` uses about 90% of the app partition
  (1058 KB). Two things to drop when room is needed:
  - `captive_portal:` saves 36 KB, with the web server it pulls in. Without
    it, the fallback access point still takes OTA updates from ESPHome.
  - `fast_tls: false` on `hame_at` saves 3 KB. TLS handshakes then take
    about twice as long: 11 s instead of 5.7 s to Hame's AWS endpoint.
- **RAM.** On the eval kit about 50 KB of heap stay free with BLE and the API.
  With the battery's cloud session open over TLS it's about 33 KB, falling to
  13–16 KB during the handshake.
- **B2500 profile gaps.** Not ported from hm2mqtt yet:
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
- **Wi-Fi provisioning.** ESPHome manages Wi-Fi. Setting up Wi-Fi from the
  Marstek app succeeds for the network ESPHome is already on; a different
  network is ignored and logged.

## Development

```bash
pip install esphome pytest
pytest -q tests
esphome compile examples/b2500-module.yaml
```

The tests build the emulator, the cloud link and the message parser with the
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
