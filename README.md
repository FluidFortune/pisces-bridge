# Pisces Bridge

Firmware that turns ESP32 dev boards into Pisces Bridge sensors —
streaming WiFi, BLE, LoRa, and GPS detections live over USB to any
host application that speaks the protocol.

**Web:** fluidfortune.com  
**Lety IDE:** lety.fluidfortune.com  
**License:** AGPL-3.0-or-later

---

## What's Pisces Bridge?

A small, cheap ESP32 device on USB becomes a sensor. The host (your
laptop, tablet, or another microcontroller) becomes the brain.

Pisces Bridge is the **protocol** they speak — JSON over USB Serial
at 115200 baud. The protocol is identical regardless of what hardware
the bridge is built on. Hosts adapt their UI based on the
`capabilities` array the bridge advertises.

The firmwares in this repo implement that protocol on different
boards.

---

## Why a Bridge instead of just running detection on the host?

- **The radios stay on the bridge** — your laptop probably doesn't
  have a LoRa SX1262 or a high-quality GPS module.
- **The host stays mobile** — phone/tablet/laptop is what you have on
  you; bridges can be tiny and battery-powered.
- **Many bridges, one host** — collect from a fleet of distributed
  sensors into one dashboard.
- **Disposable** — bridges are ~$10 and have no persistent state.
  Lose one, ship a new one.
- **Privacy** — detections only exist for as long as the host stays
  connected. The bridge itself remembers nothing.

---

## Storage Model

**Bridges don't log.** They stream. The host owns all persistence.

This is the most important architectural decision in the project. It
means:

- No SD card needed on bridges
- No partition layout to maintain
- No SPI Bus Treaty headaches
- No state corruption to recover from
- Multiple bridges can feed one host without collision
- Hosts can write to anywhere they like (file, database, cloud)

If your host disconnects, you lose the gap. Reconnect to resume.
The bridge keeps detecting in the meantime.

---

## Firmwares Available

### Generic ESP32 / ESP32-S3 (`generic/`)

The simplest firmware. Runs on any bare dev board with USB Serial.

**Capabilities:** `wifi_scan`, `ble_scan`, `sysinfo`

**Boards:** ESP32-S3 DevKitC, DevKitM, NodeMCU ESP32, generic ESP32
WROOM-32, etc.

**Cost:** $5-15

Use this if you want a tiny, focused WiFi/BLE sensor for $10.

[See `generic/README.md`](./generic/README.md)

---

### LilyGO T-Beam Supreme S3 (`tbeam-supreme/`)

Full-featured premium bridge. WiFi, BLE, LoRa, GPS, OLED — every
capability the protocol supports, all in one device.

**Capabilities:** `wifi_scan`, `ble_scan`, `lora_rx`, `gps`, `display`,
`sysinfo`

**Board:** LilyGO T-Beam Supreme S3 (any GPS variant)

**Cost:** ~$60

Use this if you want a single device that does everything Pisces
Bridge supports, with a built-in OLED for ambient feedback.

[See `tbeam-supreme/README.md`](./tbeam-supreme/README.md)

---

### Coming Soon

- **Heltec WiFi LoRa 32 V3** — LoRa + WiFi + BLE, no GPS, OLED
  display. Mid-tier ~$25 board, very common.
- **Heltec WiFi LoRa 32 V4** — same as V3 plus GPS via L76 module.

---

## Building Your Own

Each firmware is a standalone PlatformIO project. To add support for
a new board:

1. Fork this repo
2. Copy `generic/` to `<your-board>/`
3. Update `platformio.ini` for your target
4. Add capability strings to the `ready` event for whatever you support
5. Add command handlers and event emitters for new features
6. Submit a PR

The protocol is forward-compatible — hosts ignore capabilities they
don't recognize.

---

## Protocol Quick Reference

### Commands (host → device, JSON + `\n`)

```json
{"cmd":"ping"}
{"cmd":"status"}
{"cmd":"sysinfo"}
{"cmd":"wifi_scan"}
{"cmd":"wardrive_start"}
{"cmd":"wardrive_stop"}
{"cmd":"gps"}                      ; if "gps" in capabilities
{"cmd":"lora_rx_start"}            ; if "lora_rx" in capabilities
{"cmd":"lora_rx_stop"}
{"cmd":"lora_tx","hex":"DEADBEEF"} ; if "lora_rx" in capabilities
```

### Events (device → host, JSON + `\n`)

```json
{"event":"ready","os":"Pisces Bridge","version":"1.0.0",
 "device":"<board-id>","id":"<8-hex-mac>",
 "capabilities":[...]}

{"event":"wifi_seen","mac":"...","ssid":"...","rssi":...,
 "ch":...,"enc":"...","id":"..."}

{"event":"ble_seen","mac":"...","name":"...","rssi":...,"id":"..."}

{"event":"gps","valid":true,"lat":...,"lng":...,"alt_m":...,
 "sats":...,"hdop":...}

{"event":"lora_rx","len":...,"rssi":...,"snr":...,"hex":"..."}
{"event":"lora_tx_done","len":...}

{"event":"sysinfo",...}
{"event":"wardrive_status","active":true|false,"id":"..."}
{"event":"pong","ts":...}
{"event":"wifi_scan_done","count":...}
```

When GPS is available and has a fix, `wifi_seen` and `ble_seen`
events get extra `lat` and `lng` fields automatically.

---

## Hosts That Speak Pisces Bridge

- **Lety** — browser-based IDE and dashboard at lety.fluidfortune.com
- **Pisces Moon Web Emulator** — piscesdemo.fluidfortune.com
- **Pisces Moon OS Bridge App** — runs on the LilyGO T-Deck Plus,
  acts as both bridge and host
- **Custom apps** — anything that can open a serial port can build
  on this protocol

---

## License

GNU Affero General Public License v3.0 or later.

If you fork this firmware to run as part of a network service, AGPL
requires you to publish your modifications under the same license.
This is intentional — the project exists to be improved by its users,
not enclosed.

See `CLA.md` for contribution terms.

---

*Pisces Bridge · Copyright (C) 2026 Eric Becker / Fluid Fortune*  
*fluidfortune.com · AGPL-3.0-or-later*
