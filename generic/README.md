# Pisces Bridge — Generic Firmware

Turn any ESP32 dev board into a Pisces Bridge sensor.

**License:** AGPL-3.0-or-later  
**Web:** fluidfortune.com  
**Repo:** github.com/FluidFortune/pisces-bridge

---

## What This Is

Pisces Bridge is a USB Serial protocol that lets ESP32 devices act as
remote sensors for host applications like Lety, the Pisces Moon
emulator, or any custom dashboard you build. Devices broadcast WiFi
and BLE detections in real time. The host receives everything live —
nothing is logged on the device itself.

This is the **generic firmware**, designed to run on any bare ESP32 or
ESP32-S3 dev board with a USB port. No display, no LoRa, no GPS —
just WiFi and BLE detection over a single USB cable.

For boards with more peripherals, see:
- `pisces-bridge-tbeam-supreme` — full LoRa + GPS + sensors + OLED
- `pisces-bridge-heltec-v3` — LoRa + small OLED *(coming soon)*

---

## Why Use This?

- **$5-15 hardware** — ESP32 dev boards are cheap and everywhere
- **No SD card needed** — bridges don't store, they stream
- **Plug & play** — connect USB, open Lety in Chrome, click Connect
- **Multiple bridges, one host** — run a swarm of bridges feeding one dashboard
- **Disposable** — the bridge has no persistent state to worry about

---

## Hardware Compatibility

| Board | Tested | Environment |
|---|---|---|
| ESP32-S3 DevKitC-1 | ✅ | `esp32s3` |
| ESP32-S3 DevKitM-1 | ✅ | `esp32s3` |
| Generic ESP32-S3 modules | ✅ | `esp32s3` |
| ESP32 DevKit (original) | ✅ | `esp32` |
| NodeMCU ESP32 | ✅ | `esp32` |
| ESP32 WROOM-32 | ✅ | `esp32` |

Any ESP32 board with a USB Serial connection and at least 4MB flash
should work. The firmware uses Arduino framework and is small enough
to fit comfortably.

---

## Build & Flash

This is a PlatformIO project.

### Install PlatformIO

```bash
pip install platformio
```

Or use the [PlatformIO VS Code extension](https://platformio.org/install/ide?install=vscode).

### Clone and build

```bash
git clone https://github.com/FluidFortune/pisces-bridge.git
cd pisces-bridge/generic

# For ESP32-S3 boards (recommended)
pio run -e esp32s3 -t upload

# For original ESP32 boards
pio run -e esp32 -t upload
```

### Watch the device boot

```bash
pio device monitor
```

You should see:

```
{"event":"ready","os":"Pisces Bridge","version":"1.0.0",
 "device":"esp32-generic","id":"A1B2C3D4",
 "capabilities":["wifi_scan","ble_scan","sysinfo"]}
```

The board's built-in LED will blink three times on boot, then briefly
flash on each WiFi/BLE detection during wardriving.

---

## Connecting from a Host

### From Lety

1. Open `lety.fluidfortune.com` in Chrome or Edge (Web Serial required)
2. Click **Connect Device**
3. Select your ESP32 from the popup
4. Lety detects the capability list and adapts its UI accordingly —
   wardrive controls appear, but LoRa/GPS panels stay hidden since
   this firmware doesn't expose them.

### From a custom host app

Open the USB Serial port at **115200 baud**. Send JSON commands
terminated with `\n`. Receive JSON events line-by-line.

```javascript
// Example — Node.js with serialport
import { SerialPort } from 'serialport';
import { ReadlineParser } from '@serialport/parser-readline';

const port = new SerialPort({ path: '/dev/ttyACM0', baudRate: 115200 });
const parser = port.pipe(new ReadlineParser({ delimiter: '\n' }));

parser.on('data', (line) => {
  const event = JSON.parse(line);
  if (event.event === 'wifi_seen') {
    console.log(`WiFi: ${event.ssid} (${event.rssi}dBm)`);
  } else if (event.event === 'ble_seen') {
    console.log(`BLE: ${event.mac} ${event.name}`);
  }
});

// Start streaming
port.write('{"cmd":"wardrive_start"}\n');
```

---

## Protocol

### Commands (host → device)

| Command | Effect |
|---|---|
| `{"cmd":"ping"}` | Echo back a `pong` event |
| `{"cmd":"status"}` | Brief status — wardrive on/off, uptime, free heap |
| `{"cmd":"sysinfo"}` | Full system info — chip, RAM, flash, SDK |
| `{"cmd":"wifi_scan"}` | Run one WiFi scan, stream `wifi_seen` events |
| `{"cmd":"wardrive_start"}` | Begin continuous WiFi+BLE streaming |
| `{"cmd":"wardrive_stop"}` | Stop continuous streaming |
| `{"cmd":"wardrive_status"}` | Query whether wardrive is active |

### Events (device → host)

**On boot:**
```json
{"event":"ready","os":"Pisces Bridge","version":"1.0.0",
 "device":"esp32-generic","id":"A1B2C3D4",
 "capabilities":["wifi_scan","ble_scan","sysinfo"]}
```

**WiFi detection:**
```json
{"event":"wifi_seen","mac":"AA:BB:CC:DD:EE:FF","ssid":"MyNetwork",
 "rssi":-52,"ch":6,"enc":"WPA","id":"A1B2C3D4"}
```

**BLE detection:**
```json
{"event":"ble_seen","mac":"11:22:33:44:55:66","name":"iPhone",
 "rssi":-68,"id":"A1B2C3D4"}
```

**Scan complete:**
```json
{"event":"wifi_scan_done","count":17}
```

### Capabilities Field

Every bridge firmware advertises its capabilities in the `ready` event.
Hosts use this to decide which UI elements to show.

This generic firmware advertises:
- `wifi_scan` — active WiFi scanning
- `ble_scan` — passive BLE listening
- `sysinfo` — system telemetry

Other firmwares add `lora`, `gps`, `sensors`, `display`, etc. The host
reads the capability array and shows the appropriate controls.

---

## Storage Model

This firmware **never writes to local storage**. There is nothing to
persist. Detections stream live; if the host disconnects, those
detections are gone.

This is intentional. It means:
- No SD card slot needed on the bridge
- No partition layout to maintain
- No data loss anxiety on the device side
- The host (Lety, dashboards, custom apps) owns all logging
- One host can collect data from many bridges simultaneously

If your host disconnects unexpectedly, just reconnect and resume —
the bridge keeps running, detections continue, the host just missed
whatever happened during the gap.

---

## What This Firmware Does NOT Do

- **No LoRa** — requires hardware not present on bare dev boards
- **No GPS** — same reason, no module attached
- **No NFC/RFID** — these are custom add-ons; fork this firmware to add support
- **No on-device display** — the bare boards don't have one
- **No on-device logging** — see Storage Model above

For a board with all of these, see the **T-Beam Supreme S3 firmware**
in this repo.

---

## Building Your Own

This is the simplest possible Bridge firmware — ~400 lines of clean,
single-file C++. Use it as a starting point for custom hardware:

1. Fork the repo
2. Copy `generic/` to `<your-board>/`
3. Add the relevant capability strings to the `ready` event
4. Add command handlers for your hardware
5. Stream detection events using the same JSON shapes

The host applications are designed to adapt to any capability set,
so a custom firmware works out of the box once it speaks the protocol.

---

## License

AGPL-3.0-or-later. If you fork this firmware to run as part of a
network service, the AGPL requires you to publish your modifications
under the same license. This is intentional — the project exists to
be improved by its users, not enclosed.

---

*Pisces Bridge · v1.0.0 · Copyright (C) 2026 Eric Becker / Fluid Fortune*  
*fluidfortune.com · AGPL-3.0-or-later*
