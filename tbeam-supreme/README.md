# Pisces Bridge — T-Beam Supreme S3 Firmware

Full-featured Pisces Bridge for the LilyGO T-Beam Supreme S3.

**License:** AGPL-3.0-or-later

---

## What This Is

The T-Beam Supreme S3 is one of the few off-the-shelf dev boards that
combines **all four** core radios in one package: WiFi, BLE, LoRa, and
GPS. That makes it an ideal "premium bridge" — a single device that
can stream every kind of detection a Pisces Bridge protocol supports.

This firmware turns a stock T-Beam Supreme into a Pisces Bridge with:
- WiFi network detection
- BLE device detection
- LoRa packet RX (and host-initiated TX)
- GPS positioning (geo-tags every detection)
- 1.3" OLED status display
- Live JSON streaming over USB-Serial to any host

---

## Hardware

The LilyGO T-Beam Supreme S3 has:
- ESP32-S3FN8 (8MB PSRAM, 8MB Flash — 16MB on some variants)
- WiFi + BLE 5.0
- LoRa SX1262 (433/868/915MHz) on a dedicated SPI bus
- GPS — choose at order time:
  - **L76K** (Quectel) — better cost
  - **u-blox MAX-M10S** — better accuracy
- 1.3" SH1106 OLED (128×64, I2C)
- BME280 (temp/humidity/pressure)
- QMI8658 6-axis IMU
- QMC6310 magnetometer
- AXP2101 PMU
- 18650 battery holder
- USB-C

This firmware uses LoRa, GPS, OLED, and the basic radios. Sensor
support (BME280, IMU, magnetometer) is reserved for a future v1.1
of this firmware — drop us a PR if you need them sooner.

---

## Build & Flash

### Set your GPS variant

In `platformio.ini`, choose the GPS module you have:

```ini
build_flags =
    -DGPS_L76K              ; default
    ; -DGPS_UBLOX_M10S      ; uncomment for u-blox
```

### Build and upload

```bash
pio run -t upload
```

The first build downloads RadioLib, TinyGPSPlus, U8g2, NimBLE-Arduino,
and ArduinoJson — takes a few minutes once.

### Watch it boot

```bash
pio device monitor
```

You should see:

```json
{"event":"log","msg":"LoRa OK 915MHz"}
{"event":"log","msg":"GPS UART started"}
{"event":"ready","os":"Pisces Bridge","version":"1.0.0",
 "device":"tbeam-supreme-s3","id":"A1B2C3D4",
 "capabilities":["wifi_scan","ble_scan","sysinfo","display","lora_rx","gps"]}
```

The OLED will show:
```
PISCES BRIDGE READY
ID: A1B2C3D4
Awaiting host...
LoRa:OK GPS:OK
```

---

## OLED Display Layout

Once a host is connected and active, the OLED shows live status:

```
PISCES BRIDGE A1B2C3D4
─────────────────────
WD:ON  BLE:3
GPS:34.067,-118.204
LoRa:RX RSSI:-72
TX:147 RX:23
```

If the host disconnects, the display keeps updating — the device just
shows what it's *capable* of broadcasting whether or not anyone is
listening.

---

## Capabilities Advertised

The `ready` event capabilities array on this firmware includes:

- `wifi_scan` — active WiFi network discovery
- `ble_scan` — passive BLE advertising listener
- `sysinfo` — chip/heap/PSRAM telemetry
- `display` — has on-device visual status
- `lora_rx` — LoRa packet reception (and host-initiated TX)
- `gps` — GPS positioning (geo-tags WiFi/BLE detections automatically)

A capability-aware host (Lety, your custom dashboard) will show
LoRa controls, GPS panels, etc. only when these are present.

---

## Protocol Extensions (vs Generic Bridge)

In addition to the standard generic commands, this firmware supports:

| Command | Effect |
|---|---|
| `{"cmd":"gps"}` | Emit current GPS state |
| `{"cmd":"lora_rx_start"}` | Begin emitting `lora_rx` events on packets |
| `{"cmd":"lora_rx_stop"}` | Stop emitting LoRa RX events |
| `{"cmd":"lora_tx","hex":"..."}` | Transmit hex-encoded payload over LoRa |

### LoRa TX example

```json
{"cmd":"lora_tx","hex":"DEADBEEF"}
```

Transmits 4 bytes (0xDE 0xAD 0xBE 0xEF). Host responds with:

```json
{"event":"lora_tx_done","len":4}
```

### LoRa RX events

When `lora_rx_start` is active and a packet arrives:

```json
{"event":"lora_rx","len":12,"rssi":-72,"snr":8.5,
 "hex":"48656C6C6F2C20576F726C6421"}
```

The payload is hex-encoded so binary data round-trips safely. Decode
on the host:

```javascript
const bytes = event.hex.match(/.{2}/g).map(b => parseInt(b, 16));
const text = String.fromCharCode(...bytes);  // "Hello, World!"
```

### Geo-tagged WiFi/BLE events

When GPS has a fix, every `wifi_seen` and `ble_seen` event includes
`lat` and `lng` fields automatically:

```json
{"event":"wifi_seen","mac":"AA:BB:CC:DD:EE:FF","ssid":"Network",
 "rssi":-52,"ch":6,"enc":"WPA","id":"A1B2C3D4",
 "lat":34.067219,"lng":-118.204050}
```

This makes it trivial to build live wardrive maps in the host UI.

---

## Storage Model

Same as all Pisces Bridge firmwares — **no local storage**. Every
detection streams live to the host. If you want persistent wardrive
logs, the host (Lety or your custom app) saves them.

The T-Beam Supreme has flash storage that *could* be used for local
logging, but doing so would:
- Wear out the flash
- Add SPI Bus Treaty complications
- Create state synchronization headaches
- Require partition layout management

The streaming model is simpler, more reliable, and lets one host
collect from many bridges simultaneously.

---

## Power

The T-Beam Supreme runs from:
- USB-C (5V)
- 18650 Li-ion battery
- Solar via the 18650 charge controller

Bridge mode is power-hungry by design — WiFi+BLE+LoRa+GPS+OLED all
running concurrently. Expect 4-6 hours on an 18650 cell. Add a solar
panel for sustained outdoor use.

---

## License

AGPL-3.0-or-later. Same as the rest of Pisces Bridge.

---

*Pisces Bridge T-Beam Supreme S3 · v1.0.0 · Copyright (C) 2026 Eric Becker / Fluid Fortune*  
*fluidfortune.com · AGPL-3.0-or-later*
