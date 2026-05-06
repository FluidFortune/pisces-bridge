// Pisces Bridge — Generic Firmware v1.0.0
// Copyright (C) 2026 Eric Becker / Fluid Fortune
// SPDX-License-Identifier: AGPL-3.0-or-later
//
// fluidfortune.com
//
// ============================================================
//  PISCES BRIDGE — GENERIC ESP32 / ESP32-S3 FIRMWARE
//
//  Turns any bare ESP32 board into a Pisces Bridge sensor that
//  speaks the standard Bridge JSON protocol over USB Serial.
//
//  Tested boards:
//    - ESP32-S3 DevKitC-1
//    - ESP32-S3-DevKitM-1
//    - ESP32 DevKit (original, no S3)
//    - Generic NodeMCU ESP32
//
//  Capabilities exposed:
//    wifi_scan   — active WiFi network discovery
//    ble_scan    — BLE device discovery
//    sysinfo     — heap, PSRAM, CPU, uptime
//
//  NOT included on this generic firmware:
//    LoRa, GPS, sensors, displays, SD storage
//
//  For boards with these, see board-specific firmwares:
//    pisces-bridge-tbeam-supreme  (full sensor suite)
//    pisces-bridge-heltec-v3      (LoRa + OLED)
//
//  STORAGE MODEL: This firmware NEVER writes to local storage.
//  All detections stream live over Serial to the host. The host
//  (Lety, custom dashboards, etc.) owns all persistence.
//
//  PROTOCOL: JSON-over-USB-Serial at 115200 baud.
//
//  COMMANDS (host → device):
//    {"cmd":"ping"}
//    {"cmd":"status"}
//    {"cmd":"sysinfo"}
//    {"cmd":"wifi_scan"}
//    {"cmd":"wardrive_start"}   — begin streaming wifi+ble events
//    {"cmd":"wardrive_stop"}
//
//  EVENTS (device → host):
//    {"event":"ready",...}
//    {"event":"wifi_seen",...}
//    {"event":"ble_seen",...}
//    {"event":"wardrive_status",...}
//    {"event":"sysinfo",...}
// ============================================================

#include <Arduino.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <NimBLEDevice.h>

#define BRIDGE_VERSION   "1.0.0"
#define BRIDGE_BAUD      115200
#define CMD_BUF_LEN      512

// ─────────────────────────────────────────────
//  STATE
// ─────────────────────────────────────────────
static bool wardrive_active = false;
static unsigned long last_wifi_scan_ms = 0;
static unsigned long last_ble_scan_ms = 0;
static char device_id[12] = "????????";

// LED feedback (most ESP32 boards have a built-in LED)
// Adjust LED_PIN if your board uses a different pin
#ifndef LED_BUILTIN
#define LED_BUILTIN 2
#endif

// ─────────────────────────────────────────────
//  BLE SCAN STATE
// ─────────────────────────────────────────────
static NimBLEScan* bleScan = nullptr;
static bool nimble_init_ok = false;

// Capture detections in the BLE callback, drain in the main loop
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
            // Sanitize for JSON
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
    digitalWrite(LED_BUILTIN, HIGH);
    delay(2);
    digitalWrite(LED_BUILTIN, LOW);
}

// ─────────────────────────────────────────────
//  EVENT EMITTERS
// ─────────────────────────────────────────────
static void emitReady() {
    Serial.printf(
      "{\"event\":\"ready\","
      "\"os\":\"Pisces Bridge\","
      "\"version\":\"%s\","
      "\"device\":\"esp32-generic\","
      "\"id\":\"%s\","
      "\"capabilities\":[\"wifi_scan\",\"ble_scan\",\"sysinfo\"]}\n",
      BRIDGE_VERSION, device_id);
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
      "\"uptime_s\":%lu,"
      "\"free_heap\":%u}\n",
      device_id,
      wardrive_active ? "true" : "false",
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
      "\"sdk\":\"%s\"}\n",
      ESP.getChipModel(),
      ESP.getCpuFreqMHz(),
      (unsigned)ESP.getFlashChipSize(),
      (unsigned)ESP.getFreeHeap(),
      (unsigned)ESP.getHeapSize(),
      (unsigned)ESP.getFreePsram(),
      (unsigned)ESP.getPsramSize(),
      (unsigned long)(millis() / 1000),
      ESP.getSdkVersion());
}

static void emitWardriveStatus() {
    Serial.printf(
      "{\"event\":\"wardrive_status\","
      "\"active\":%s,"
      "\"id\":\"%s\"}\n",
      wardrive_active ? "true" : "false",
      device_id);
}

// ─────────────────────────────────────────────
//  WIFI SCAN
//  Emits one wifi_seen event per network found.
//  Blocks ~3-5 seconds during the scan.
// ─────────────────────────────────────────────
static void doWifiScan() {
    int n = WiFi.scanNetworks(false, true);
    if (n < 0) {
        emitError("WiFi scan failed");
        return;
    }

    // Stream each network as a separate event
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
        // Sanitize for JSON
        for (int j = 0; ssidBuf[j]; j++) {
            if (ssidBuf[j] == '"' || ssidBuf[j] == '\\') ssidBuf[j] = '_';
        }

        Serial.printf(
          "{\"event\":\"wifi_seen\","
          "\"mac\":\"%s\","
          "\"ssid\":\"%s\","
          "\"rssi\":%d,"
          "\"ch\":%d,"
          "\"enc\":\"%s\","
          "\"id\":\"%s\"}\n",
          macBuf, ssidBuf,
          WiFi.RSSI(i), WiFi.channel(i),
          WiFi.encryptionType(i) == WIFI_AUTH_OPEN ? "OPEN" : "WPA",
          device_id);

        blink_activity();
    }
    WiFi.scanDelete();

    // Final summary event so host knows the scan is done
    Serial.printf("{\"event\":\"wifi_scan_done\",\"count\":%d}\n", n);
}

// ─────────────────────────────────────────────
//  BLE QUEUE DRAIN
//  Called from the main loop when wardrive is active.
//  Emits one ble_seen event per detection.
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

        Serial.printf(
          "{\"event\":\"ble_seen\","
          "\"mac\":\"%s\","
          "\"name\":\"%s\","
          "\"rssi\":%d,"
          "\"id\":\"%s\"}\n",
          r.mac, r.name, r.rssi, device_id);

        blink_activity();
    }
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
    else if (strcmp(cmd, "wardrive_status") == 0)  emitWardriveStatus();
    else if (strcmp(cmd, "wardrive_start") == 0) {
        wardrive_active = true;
        initBLE();
        if (bleScan) bleScan->start(0, nullptr, false);  // continuous
        emitWardriveStatus();
    }
    else if (strcmp(cmd, "wardrive_stop") == 0) {
        wardrive_active = false;
        if (bleScan) bleScan->stop();
        emitWardriveStatus();
    }
    else {
        emitError("Unknown command");
    }
}

// ─────────────────────────────────────────────
//  SETUP & MAIN LOOP
// ─────────────────────────────────────────────
void setup() {
    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);

    Serial.begin(BRIDGE_BAUD);
    delay(500);   // Let host enumerate USB

    WiFi.mode(WIFI_STA);
    WiFi.disconnect();

    compute_device_id();

    // Greeting blink: 3 quick blinks so the user knows we booted
    for (int i = 0; i < 3; i++) {
        digitalWrite(LED_BUILTIN, HIGH); delay(80);
        digitalWrite(LED_BUILTIN, LOW);  delay(80);
    }

    emitReady();
}

void loop() {
    // ── Read USB Serial commands ──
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

    // ── Active wardriving — drain BLE queue, periodic WiFi scan ──
    if (wardrive_active) {
        drainBLEQueue();

        // Auto-rescan WiFi every 30 seconds
        if (millis() - last_wifi_scan_ms > 30000) {
            doWifiScan();
            last_wifi_scan_ms = millis();
        }
    }

    delay(10);
    yield();
}
