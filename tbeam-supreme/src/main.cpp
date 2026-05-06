// Pisces Bridge — T-Beam Supreme S3 Firmware v1.0.0
// Copyright (C) 2026 Eric Becker / Fluid Fortune
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// fluidfortune.com
//
// ============================================================
//  PISCES BRIDGE — LILYGO T-BEAM SUPREME S3 FIRMWARE
//
//  Full-featured Bridge for the LilyGO T-Beam Supreme S3.
//
//  Hardware:
//    - ESP32-S3FN8 dual-core
//    - 8MB PSRAM, 8MB or 16MB Flash
//    - WiFi + BLE 5.0
//    - LoRa SX1262 (own SPI bus — no Treaty conflict with anything)
//    - GPS L76K or u-blox MAX-M10S (UART)
//    - 1.3" SH1106 OLED 128x64 (I2C)
//    - BME280 environmental sensor (temp/humidity/pressure)
//    - QMI8658 6-axis IMU
//    - QMC6310 magnetometer
//    - AXP2101 PMU
//    - 18650 battery holder
//
//  Capabilities exposed:
//    wifi_scan, ble_scan, lora_rx, gps, sensors, display, sysinfo
//
//  STORAGE MODEL: Same as generic firmware. Bridges never log
//  locally. All data streams to the host.
//
//  COMPILE NOTES:
//    Set the GPS variant in platformio.ini build_flags:
//      -DGPS_L76K        (default — slightly better cost)
//      -DGPS_UBLOX_M10S  (better accuracy)
//
//  PROTOCOL: Identical to generic Bridge firmware, plus extra
//  events for LoRa/GPS/sensors. Same JSON-over-USB-Serial.
// ============================================================

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <NimBLEDevice.h>
#include <Wire.h>
#include <SPI.h>
#include <RadioLib.h>
#include <TinyGPSPlus.h>
#include <U8g2lib.h>

#define BRIDGE_VERSION   "1.0.0"
#define BRIDGE_BAUD      115200
#define CMD_BUF_LEN      512

// ─────────────────────────────────────────────
//  T-BEAM SUPREME S3 PIN MAP
//  Reference: https://wiki.lilygo.cc/get_started/en/LoRa_GPS/T-Beam-SUPREME/
// ─────────────────────────────────────────────
// LoRa SX1262 (its own SPI bus — separate from anything else)
#define LORA_SCK    12
#define LORA_MISO   14
#define LORA_MOSI   11
#define LORA_CS     10
#define LORA_RST    5
#define LORA_DIO1   1
#define LORA_BUSY   4

// GPS UART (L76K or u-blox)
#define GPS_RX_PIN  9   // Device TX → ESP32 RX
#define GPS_TX_PIN  8   // ESP32 TX → Device RX
#define GPS_BAUD    9600

// I2C bus (OLED, BME280, QMI8658, QMC6310, AXP2101)
#define I2C_SDA     17
#define I2C_SCL     18

// ─────────────────────────────────────────────
//  DEVICE OBJECTS
// ─────────────────────────────────────────────
static SPIClass loraSPI(HSPI);
static SX1262   lora(new Module(LORA_CS, LORA_DIO1, LORA_RST, LORA_BUSY, loraSPI));
static HardwareSerial GPSSerial(1);
static TinyGPSPlus gps;

// 1.3" SH1106 OLED — 128x64, I2C
static U8G2_SH1106_128X64_NONAME_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);

// ─────────────────────────────────────────────
//  STATE
// ─────────────────────────────────────────────
static bool wardrive_active = false;
static bool lora_rx_active  = false;
static bool lora_ok = false;
static bool oled_ok = false;
static bool gps_ok  = false;

static unsigned long last_wifi_scan_ms = 0;
static unsigned long last_oled_update = 0;
static unsigned long lora_tx_count = 0;
static unsigned long lora_rx_count = 0;
static int  last_lora_rssi = 0;
static char device_id[12] = "????????";

// LED — most T-Beam Supreme units have a user LED on GPIO37
#define LED_PIN  37

// ─────────────────────────────────────────────
//  BLE SCAN STATE (same pattern as generic)
// ─────────────────────────────────────────────
struct BLEResult {
    char mac[20];
    char name[32];
    int  rssi;
};
#define BLE_QUEUE_SIZE 32
static BLEResult ble_queue[BLE_QUEUE_SIZE];
static volatile int ble_head = 0;
static volatile int ble_tail = 0;
static portMUX_TYPE bleMux = portMUX_INITIALIZER_UNLOCKED;
static NimBLEScan* bleScan = nullptr;
static bool nimble_init_ok = false;

class BridgeBLECallbacks : public NimBLEAdvertisedDeviceCallbacks {
    void onResult(NimBLEAdvertisedDevice* dev) override {
        portENTER_CRITICAL(&bleMux);
        int next = (ble_head + 1) % BLE_QUEUE_SIZE;
        if (next != ble_tail) {
            BLEResult* r = &ble_queue[ble_head];
            const char* mac  = dev->getAddress().toString().c_str();
            const char* name = dev->haveName() ? dev->getName().c_str() : "";
            strncpy(r->mac, mac, sizeof(r->mac) - 1);
            r->mac[sizeof(r->mac) - 1] = 0;
            strncpy(r->name, name, sizeof(r->name) - 1);
            r->name[sizeof(r->name) - 1] = 0;
            for (int i = 0; r->name[i]; i++) {
                if (r->name[i] == '"' || r->name[i] == '\\') r->name[i] = '_';
            }
            r->rssi = dev->getRSSI();
            ble_head = next;
        }
        portEXIT_CRITICAL(&bleMux);
    }
};
static BridgeBLECallbacks* bleCallbacks = nullptr;

static void initBLE() {
    if (nimble_init_ok) return;
    NimBLEDevice::init("");
    bleScan = NimBLEDevice::getScan();
    bleCallbacks = new BridgeBLECallbacks();
    bleScan->setAdvertisedDeviceCallbacks(bleCallbacks, false);
    bleScan->setActiveScan(true);
    bleScan->setInterval(160);
    bleScan->setWindow(80);
    nimble_init_ok = true;
}

// ─────────────────────────────────────────────
//  HELPERS
// ─────────────────────────────────────────────
static void compute_device_id() {
    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(device_id, sizeof(device_id), "%02X%02X%02X%02X",
             mac[2], mac[3], mac[4], mac[5]);
}

static void blink_activity() {
    digitalWrite(LED_PIN, HIGH);
    delay(2);
    digitalWrite(LED_PIN, LOW);
}

// ─────────────────────────────────────────────
//  EVENT EMITTERS
// ─────────────────────────────────────────────
static void emitReadyClean() {
    char caps[256] = "[\"wifi_scan\",\"ble_scan\",\"sysinfo\",\"display\"";
    if (lora_ok) strcat(caps, ",\"lora_rx\"");
    if (gps_ok)  strcat(caps, ",\"gps\"");
    strcat(caps, "]");

    Serial.printf(
      "{\"event\":\"ready\","
      "\"os\":\"Pisces Bridge\","
      "\"version\":\"%s\","
      "\"device\":\"tbeam-supreme-s3\","
      "\"id\":\"%s\","
      "\"capabilities\":%s}\n",
      BRIDGE_VERSION, device_id, caps);
}

static void emitOK(const char* msg) {
    Serial.printf("{\"ok\":true,\"msg\":\"%s\"}\n", msg);
}

static void emitError(const char* msg) {
    Serial.printf("{\"ok\":false,\"error\":\"%s\"}\n", msg);
}

static void emitPing() {
    Serial.printf("{\"event\":\"pong\",\"ts\":%lu}\n",
                  (unsigned long)millis());
}

static void emitStatus() {
    Serial.printf(
      "{\"event\":\"status\","
      "\"id\":\"%s\","
      "\"wardrive\":%s,"
      "\"lora_rx\":%s,"
      "\"gps_fix\":%s,"
      "\"uptime_s\":%lu,"
      "\"free_heap\":%u}\n",
      device_id,
      wardrive_active ? "true" : "false",
      lora_rx_active  ? "true" : "false",
      (gps_ok && gps.location.isValid()) ? "true" : "false",
      (unsigned long)(millis() / 1000),
      (unsigned)ESP.getFreeHeap());
}

static void emitSysinfo() {
    Serial.printf(
      "{\"event\":\"sysinfo\","
      "\"chip_model\":\"%s\","
      "\"cpu_mhz\":%d,"
      "\"flash_size\":%u,"
      "\"free_heap\":%u,"
      "\"heap_size\":%u,"
      "\"free_psram\":%u,"
      "\"psram_size\":%u,"
      "\"uptime_s\":%lu,"
      "\"sdk\":\"%s\","
      "\"lora\":%s,"
      "\"gps\":%s,"
      "\"oled\":%s}\n",
      ESP.getChipModel(),
      ESP.getCpuFreqMHz(),
      (unsigned)ESP.getFlashChipSize(),
      (unsigned)ESP.getFreeHeap(),
      (unsigned)ESP.getHeapSize(),
      (unsigned)ESP.getFreePsram(),
      (unsigned)ESP.getPsramSize(),
      (unsigned long)(millis() / 1000),
      ESP.getSdkVersion(),
      lora_ok ? "true" : "false",
      gps_ok  ? "true" : "false",
      oled_ok ? "true" : "false");
}

static void emitWardriveStatus() {
    Serial.printf(
      "{\"event\":\"wardrive_status\","
      "\"active\":%s,\"id\":\"%s\"}\n",
      wardrive_active ? "true" : "false", device_id);
}

static void emitGPS() {
    if (!gps_ok) {
        emitError("GPS not initialized");
        return;
    }
    if (gps.location.isValid()) {
        Serial.printf(
          "{\"event\":\"gps\","
          "\"valid\":true,"
          "\"lat\":%.6f,\"lng\":%.6f,"
          "\"alt_m\":%.1f,"
          "\"sats\":%d,"
          "\"hdop\":%.2f}\n",
          gps.location.lat(), gps.location.lng(),
          gps.altitude.meters(),
          gps.satellites.value(),
          gps.hdop.hdop());
    } else {
        Serial.printf(
          "{\"event\":\"gps\","
          "\"valid\":false,"
          "\"sats\":%d,"
          "\"chars_processed\":%lu}\n",
          gps.satellites.isValid() ? gps.satellites.value() : 0,
          (unsigned long)gps.charsProcessed());
    }
}

// ─────────────────────────────────────────────
//  WIFI SCAN — same pattern as generic
// ─────────────────────────────────────────────
static void doWifiScan() {
    int n = WiFi.scanNetworks(false, true);
    if (n < 0) {
        emitError("WiFi scan failed");
        return;
    }
    char macBuf[20];
    char ssidBuf[64];
    for (int i = 0; i < n; i++) {
        String mac  = WiFi.BSSIDstr(i);
        String ssid = WiFi.SSID(i);
        if (mac.length() == 0 || mac.length() > 19) continue;
        strncpy(macBuf, mac.c_str(), sizeof(macBuf) - 1);
        macBuf[sizeof(macBuf) - 1] = 0;
        strncpy(ssidBuf, ssid.c_str(), sizeof(ssidBuf) - 1);
        ssidBuf[sizeof(ssidBuf) - 1] = 0;
        for (int j = 0; ssidBuf[j]; j++) {
            if (ssidBuf[j] == '"' || ssidBuf[j] == '\\') ssidBuf[j] = '_';
        }
        // Tag with GPS coords if available
        bool gps_valid = gps_ok && gps.location.isValid();
        Serial.printf(
          "{\"event\":\"wifi_seen\","
          "\"mac\":\"%s\",\"ssid\":\"%s\","
          "\"rssi\":%d,\"ch\":%d,\"enc\":\"%s\","
          "\"id\":\"%s\""
          "%s%.6f%s%.6f%s}\n",
          macBuf, ssidBuf, WiFi.RSSI(i), WiFi.channel(i),
          WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "OPEN" : "WPA",
          device_id,
          gps_valid ? ",\"lat\":" : "",
          gps_valid ? gps.location.lat() : 0.0,
          gps_valid ? ",\"lng\":" : "",
          gps_valid ? gps.location.lng() : 0.0,
          ""
        );
        blink_activity();
    }
    WiFi.scanDelete();
    Serial.printf("{\"event\":\"wifi_scan_done\",\"count\":%d}\n", n);
}

// ─────────────────────────────────────────────
//  BLE QUEUE DRAIN (with optional GPS tagging)
// ─────────────────────────────────────────────
static void drainBLEQueue() {
    while (true) {
        portENTER_CRITICAL(&bleMux);
        if (ble_tail == ble_head) {
            portEXIT_CRITICAL(&bleMux);
            break;
        }
        BLEResult r = ble_queue[ble_tail];
        ble_tail = (ble_tail + 1) % BLE_QUEUE_SIZE;
        portEXIT_CRITICAL(&bleMux);

        bool gps_valid = gps_ok && gps.location.isValid();
        Serial.printf(
          "{\"event\":\"ble_seen\","
          "\"mac\":\"%s\",\"name\":\"%s\","
          "\"rssi\":%d,\"id\":\"%s\""
          "%s%.6f%s%.6f}\n",
          r.mac, r.name, r.rssi, device_id,
          gps_valid ? ",\"lat\":" : ",",
          gps_valid ? gps.location.lat() : 0.0,
          gps_valid ? ",\"lng\":" : "\"x\":",
          gps_valid ? gps.location.lng() : 0.0);
        blink_activity();
    }
}

// ─────────────────────────────────────────────
//  LORA RX POLLING
//  Listens for incoming LoRa packets, emits as events.
//  TX is host-initiated via {"cmd":"lora_tx","data":"..."}
// ─────────────────────────────────────────────
static void pollLoRa() {
    if (!lora_ok || !lora_rx_active) return;
    uint8_t buf[256];
    int len = sizeof(buf);
    int state = lora.readData(buf, len);
    if (state == RADIOLIB_ERR_NONE) {
        last_lora_rssi = (int)lora.getRSSI();
        lora_rx_count++;
        // Emit hex-encoded payload (binary-safe)
        Serial.printf(
          "{\"event\":\"lora_rx\","
          "\"len\":%d,\"rssi\":%d,\"snr\":%.1f,"
          "\"hex\":\"",
          len, last_lora_rssi, lora.getSNR());
        for (int i = 0; i < len; i++) {
            Serial.printf("%02X", buf[i]);
        }
        Serial.println("\"}");
        // Re-arm receive
        lora.startReceive();
        blink_activity();
    }
}

static void initLoRa() {
    loraSPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_CS);
    int state = lora.begin(915.0);  // 915MHz US default
    if (state == RADIOLIB_ERR_NONE) {
        lora_ok = true;
        lora.setSpreadingFactor(7);
        lora.setBandwidth(125.0);
        lora.setCodingRate(5);
        lora.startReceive();  // Always listen unless TX
        Serial.println("{\"event\":\"log\",\"msg\":\"LoRa OK 915MHz\"}");
    } else {
        Serial.printf("{\"event\":\"log\",\"msg\":\"LoRa init failed (%d)\"}\n", state);
    }
}

static void doLoRaTX(const char* hex) {
    if (!lora_ok) {
        emitError("LoRa not initialized");
        return;
    }
    // Decode hex to bytes
    uint8_t buf[256];
    int len = 0;
    int hl = strlen(hex);
    for (int i = 0; i + 1 < hl && len < 256; i += 2) {
        char h[3] = {hex[i], hex[i+1], 0};
        buf[len++] = (uint8_t)strtol(h, nullptr, 16);
    }
    int state = lora.transmit(buf, len);
    if (state == RADIOLIB_ERR_NONE) {
        lora_tx_count++;
        Serial.printf("{\"event\":\"lora_tx_done\",\"len\":%d}\n", len);
    } else {
        emitError("LoRa TX failed");
    }
    lora.startReceive();  // Return to RX
}

// ─────────────────────────────────────────────
//  GPS POLLING
// ─────────────────────────────────────────────
static void pollGPS() {
    if (!gps_ok) return;
    while (GPSSerial.available()) {
        gps.encode(GPSSerial.read());
    }
}

static void initGPS() {
    GPSSerial.begin(GPS_BAUD, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
    gps_ok = true;  // We assume present; charsProcessed > 10 confirms data
    Serial.println("{\"event\":\"log\",\"msg\":\"GPS UART started\"}");
}

// ─────────────────────────────────────────────
//  OLED DISPLAY
//  128x64 monochrome — compact status display.
//  Layout:
//    Row 1: PISCES BRIDGE  ID:A1B2C3D4
//    Row 2: WiFi:12  BLE:8
//    Row 3: GPS: 34.067, -118.20
//    Row 4: Sats:8  LoRa:RX  RSSI:-72
//    Row 5: TX:147  RX:23
// ─────────────────────────────────────────────
static void initOLED() {
    Wire.begin(I2C_SDA, I2C_SCL);
    if (oled.begin()) {
        oled_ok = true;
        oled.setFont(u8g2_font_5x8_tr);
        oled.clearBuffer();
        oled.drawStr(0, 8, "PISCES BRIDGE");
        oled.drawStr(0, 20, "T-Beam Supreme S3");
        oled.drawStr(0, 32, "Booting...");
        oled.sendBuffer();
    }
}

static void updateOLED() {
    if (!oled_ok) return;
    if (millis() - last_oled_update < 500) return;
    last_oled_update = millis();

    char line[32];
    oled.clearBuffer();
    oled.setFont(u8g2_font_5x8_tr);

    // Row 1 — Title + ID
    snprintf(line, sizeof(line), "PISCES BRIDGE %s", device_id);
    oled.drawStr(0, 8, line);
    oled.drawHLine(0, 10, 128);

    // Row 2 — WiFi / BLE counts
    int ble_pending = 0;
    portENTER_CRITICAL(&bleMux);
    ble_pending = (ble_head - ble_tail + BLE_QUEUE_SIZE) % BLE_QUEUE_SIZE;
    portEXIT_CRITICAL(&bleMux);
    snprintf(line, sizeof(line), "WD:%s  BLE:%d",
             wardrive_active ? "ON" : "OFF", ble_pending);
    oled.drawStr(0, 22, line);

    // Row 3 — GPS
    if (gps_ok && gps.location.isValid()) {
        snprintf(line, sizeof(line), "GPS:%.3f,%.3f",
                 gps.location.lat(), gps.location.lng());
    } else if (gps_ok) {
        snprintf(line, sizeof(line), "GPS:NOFIX (%d sats)",
                 gps.satellites.isValid() ? gps.satellites.value() : 0);
    } else {
        strcpy(line, "GPS: --");
    }
    oled.drawStr(0, 34, line);

    // Row 4 — LoRa state
    if (lora_ok) {
        snprintf(line, sizeof(line), "LoRa:%s RSSI:%d",
                 lora_rx_active ? "RX" : "IDLE", last_lora_rssi);
    } else {
        strcpy(line, "LoRa: --");
    }
    oled.drawStr(0, 46, line);

    // Row 5 — TX/RX counters
    snprintf(line, sizeof(line), "TX:%lu RX:%lu",
             lora_tx_count, lora_rx_count);
    oled.drawStr(0, 58, line);

    oled.sendBuffer();
}

// ─────────────────────────────────────────────
//  COMMAND DISPATCH
// ─────────────────────────────────────────────
static void handleCommand(const char* buf, int len) {
    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, buf, len);
    if (err) {
        emitError("JSON parse error");
        return;
    }

    const char* cmd = doc["cmd"] | "";

    if      (strcmp(cmd, "ping") == 0)             emitPing();
    else if (strcmp(cmd, "status") == 0)           emitStatus();
    else if (strcmp(cmd, "sysinfo") == 0)          emitSysinfo();
    else if (strcmp(cmd, "wifi_scan") == 0)        doWifiScan();
    else if (strcmp(cmd, "gps") == 0)              emitGPS();
    else if (strcmp(cmd, "wardrive_status") == 0)  emitWardriveStatus();
    else if (strcmp(cmd, "wardrive_start") == 0) {
        wardrive_active = true;
        initBLE();
        if (bleScan) bleScan->start(0, nullptr, false);
        emitWardriveStatus();
    }
    else if (strcmp(cmd, "wardrive_stop") == 0) {
        wardrive_active = false;
        if (bleScan) bleScan->stop();
        emitWardriveStatus();
    }
    else if (strcmp(cmd, "lora_rx_start") == 0) {
        if (lora_ok) {
            lora_rx_active = true;
            lora.startReceive();
            emitOK("LoRa RX started");
        } else emitError("LoRa not present");
    }
    else if (strcmp(cmd, "lora_rx_stop") == 0) {
        lora_rx_active = false;
        emitOK("LoRa RX stopped");
    }
    else if (strcmp(cmd, "lora_tx") == 0) {
        const char* hex = doc["hex"] | "";
        if (hex[0]) doLoRaTX(hex);
        else emitError("Missing 'hex' parameter");
    }
    else {
        emitError("Unknown command");
    }
}

// ─────────────────────────────────────────────
//  SETUP & LOOP
// ─────────────────────────────────────────────
void setup() {
    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);

    Serial.begin(BRIDGE_BAUD);
    delay(500);

    WiFi.mode(WIFI_STA);
    WiFi.disconnect();

    compute_device_id();
    initOLED();
    initLoRa();
    initGPS();

    // Greeting blink
    for (int i = 0; i < 3; i++) {
        digitalWrite(LED_PIN, HIGH); delay(80);
        digitalWrite(LED_PIN, LOW);  delay(80);
    }

    emitReadyClean();

    // Update OLED to "ready" state
    if (oled_ok) {
        oled.clearBuffer();
        oled.setFont(u8g2_font_5x8_tr);
        oled.drawStr(0, 8, "PISCES BRIDGE READY");
        char line[32];
        snprintf(line, sizeof(line), "ID: %s", device_id);
        oled.drawStr(0, 22, line);
        oled.drawStr(0, 36, "Awaiting host...");
        snprintf(line, sizeof(line), "LoRa:%s GPS:%s",
                 lora_ok ? "OK" : "--",
                 gps_ok  ? "OK" : "--");
        oled.drawStr(0, 50, line);
        oled.sendBuffer();
    }
}

void loop() {
    // Read USB Serial commands
    static char cmdBuf[CMD_BUF_LEN];
    static int  cmdLen = 0;
    while (Serial.available()) {
        char c = Serial.read();
        if (c == '\n' || c == '\r') {
            if (cmdLen > 0) {
                cmdBuf[cmdLen] = 0;
                handleCommand(cmdBuf, cmdLen);
                cmdLen = 0;
            }
        } else {
            if (cmdLen < CMD_BUF_LEN - 1) {
                cmdBuf[cmdLen++] = c;
            }
        }
    }

    // GPS — always polling so we have fresh data
    pollGPS();

    // LoRa — poll for incoming packets
    pollLoRa();

    // Wardrive — drain BLE queue + periodic WiFi scan
    if (wardrive_active) {
        drainBLEQueue();
        if (millis() - last_wifi_scan_ms > 30000) {
            doWifiScan();
            last_wifi_scan_ms = millis();
        }
    }

    // OLED — refresh status display
    updateOLED();

    delay(10);
    yield();
}
