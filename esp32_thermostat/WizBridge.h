#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include "ThermostatSecrets.h"

inline SemaphoreHandle_t g_sslMutex = nullptr;

inline void initSslMutex() {
  if (g_sslMutex == nullptr) {
    g_sslMutex = xSemaphoreCreateMutex();
  }
}

class SslLockGuard {
  bool locked;
public:
  SslLockGuard(uint32_t timeoutMs = 4500) : locked(false) {
    if (g_sslMutex != nullptr) {
      locked = (xSemaphoreTake(g_sslMutex, pdMS_TO_TICKS(timeoutMs)) == pdTRUE);
    } else {
      locked = true;
    }
  }
  ~SslLockGuard() {
    if (locked && g_sslMutex != nullptr) {
      xSemaphoreGive(g_sslMutex);
    }
  }
  bool acquired() const { return locked; }
};

extern String firebaseIdToken;
extern String firebaseLocalId;
bool firebaseEnsureAuth();

#ifndef FIREBASE_HOST
#define FIREBASE_HOST "termometer-4b9d6-default-rtdb.europe-west1.firebasedatabase.app"
#endif

namespace WizBridge {

static WiFiUDP wizUdp;
static bool udpInitialized = false;
static const uint16_t WIZ_PORT = 38899;
static const uint32_t WIZ_POLL_MS = 2500;
static const uint32_t WIZ_STATUS_REFRESH_MS = 20000;

struct LightTracker {
  bool bootSynced = false;
  String lastCmdId;
  String lastCmdStatus;
  uint32_t lastReportMs = 0;
  bool bleLastState = false;
  int bleLastDim = 100;
};

static LightTracker trackers[8];
static uint32_t lastWizPollMs = 0;

// =========================================================================
// BLEDOB / Magic Home / LED BLE (0.0.0.1) Kontrolcüsü (NimBLE 2.x uyumlu)
// =========================================================================
static bool bleInitialized = false;
static NimBLEClient* bleClient = nullptr;
static NimBLERemoteCharacteristic* bleWriteChar = nullptr;
static bool hasTargetBleAddr = false;
static NimBLEAddress targetBleAddr;
static uint32_t lastBleScanAttemptMs = 0;

static const char* BLE_SERVICE_UUIDS[] = {
  "0000fff0-0000-1000-8000-00805f9b34fb",
  "0000ffe5-0000-1000-8000-00805f9b34fb",
  "0000ffe0-0000-1000-8000-00805f9b34fb"
};

static const char* BLE_CHAR_UUIDS[] = {
  "0000fff3-0000-1000-8000-00805f9b34fb",
  "0000ffe9-0000-1000-8000-00805f9b34fb",
  "0000ffe1-0000-1000-8000-00805f9b34fb"
};

inline void ensureBleInit() {
  if (!bleInitialized) {
    NimBLEDevice::init("ESP32_Termostat");
    NimBLEDevice::setPower(9);
    bleInitialized = true;
  }
}

inline bool connectBleLed() {
  ensureBleInit();
  if (bleClient != nullptr && bleClient->isConnected() && bleWriteChar != nullptr) {
    return true;
  }

  uint32_t now = millis();
  if (!hasTargetBleAddr && (now - lastBleScanAttemptMs < 15000)) {
    return false;
  }

  if (!hasTargetBleAddr) {
    lastBleScanAttemptMs = now;
    Serial.println("[BLE] BLEDOB araniyor (2 sn tarama)...");
    NimBLEScan* pScan = NimBLEDevice::getScan();
    pScan->setActiveScan(true);
    NimBLEScanResults results = pScan->getResults(2000, false);
    for (int i = 0; i < results.getCount(); i++) {
      const NimBLEAdvertisedDevice* dev = results.getDevice(i);
      if (dev == nullptr) continue;
      String devName = dev->getName().c_str();
      String upperName = devName;
      upperName.toUpperCase();
      if (upperName.indexOf("BLEDOB") >= 0 ||
          upperName.indexOf("BLEDOM") >= 0 ||
          upperName.indexOf("LED") >= 0 ||
          upperName.indexOf("MELK") >= 0) {
        Serial.printf("[BLE] Hedef cihaz bulundu: %s (%s)\n",
                      devName.c_str(), dev->getAddress().toString().c_str());
        targetBleAddr = dev->getAddress();
        hasTargetBleAddr = true;
        break;
      }
    }
    pScan->clearResults();
  }

  if (!hasTargetBleAddr) {
    Serial.println("[BLE] BLEDOB bulunamadi (Telefon uygulamasini kapatin ve fisini kontrol edin)");
    return false;
  }

  if (bleClient == nullptr) {
    bleClient = NimBLEDevice::createClient();
    bleClient->setConnectTimeout(3000);
  }

  if (!bleClient->isConnected()) {
    if (!bleClient->connect(targetBleAddr)) {
      Serial.println("[BLE] Baglanti kurulamadi, yeniden taranacak.");
      hasTargetBleAddr = false;
      return false;
    }
  }

  bleWriteChar = nullptr;
  for (int i = 0; i < 3; i++) {
    NimBLERemoteService* pSvc = bleClient->getService(BLE_SERVICE_UUIDS[i]);
    if (pSvc != nullptr) {
      for (int j = 0; j < 3; j++) {
        NimBLERemoteCharacteristic* pChr = pSvc->getCharacteristic(BLE_CHAR_UUIDS[j]);
        if (pChr != nullptr && (pChr->canWrite() || pChr->canWriteNoResponse())) {
          bleWriteChar = pChr;
          break;
        }
      }
      if (bleWriteChar != nullptr) break;
    }
  }

  if (bleWriteChar == nullptr) {
    const auto& services = bleClient->getServices(true);
    for (auto* pSvc : services) {
      if (pSvc == nullptr) continue;
      const auto& chars = pSvc->getCharacteristics(true);
      for (auto* pChr : chars) {
        if (pChr != nullptr && (pChr->canWriteNoResponse() || pChr->canWrite())) {
          bleWriteChar = pChr;
          break;
        }
      }
      if (bleWriteChar != nullptr) break;
    }
  }

  if (bleWriteChar == nullptr) {
    Serial.println("[BLE] Yazma karakteristigi bulunamadi.");
    bleClient->disconnect();
    hasTargetBleAddr = false;
    return false;
  }

  Serial.println("[BLE] BLEDOB baglantisi hazir!");
  return true;
}

inline bool writeBlePacket(const uint8_t* data, size_t len) {
  if (!connectBleLed() || bleWriteChar == nullptr) return false;
  bool withResponse = !bleWriteChar->canWriteNoResponse();
  return bleWriteChar->writeValue(data, len, withResponse);
}

inline bool applyBleCommand(JsonObjectConst params, int idx) {
  if (!connectBleLed()) return false;

  bool ok = true;
  if (!params["state"].isNull()) {
    bool on = (bool)params["state"];
    uint8_t powerCmd[9] = { 0x7E, 0x00, 0x04, (uint8_t)(on ? 0x01 : 0x00), 0x00, 0x00, 0x00, 0x00, 0xEF };
    ok = writeBlePacket(powerCmd, sizeof(powerCmd));
    if (ok) trackers[idx].bleLastState = on;
    delay(35);
  }

  if (!params["dimming"].isNull()) {
    int dim = constrain((int)params["dimming"], 10, 100);
    uint8_t dimCmd[9] = { 0x7E, 0x00, 0x01, (uint8_t)dim, 0x00, 0x00, 0x00, 0x00, 0xEF };
    if (writeBlePacket(dimCmd, sizeof(dimCmd))) {
      trackers[idx].bleLastDim = dim;
    }
    delay(35);
  }

  if (!params["r"].isNull() && !params["g"].isNull() && !params["b"].isNull()) {
    uint8_t r = (uint8_t)constrain((int)params["r"], 0, 255);
    uint8_t g = (uint8_t)constrain((int)params["g"], 0, 255);
    uint8_t b = (uint8_t)constrain((int)params["b"], 0, 255);
    uint8_t rgbCmd[9] = { 0x7E, 0x00, 0x05, 0x03, r, g, b, 0x00, 0xEF };
    ok = writeBlePacket(rgbCmd, sizeof(rgbCmd)) && ok;
  } else if (!params["temp"].isNull()) {
    int temp = constrain((int)params["temp"], 2200, 6500);
    uint8_t r = 255, g = 240, b = 220;
    if (temp <= 3200) {
      r = 255; g = 180; b = 90;
    } else if (temp >= 5500) {
      r = 220; g = 235; b = 255;
    }
    uint8_t rgbCmd[9] = { 0x7E, 0x00, 0x05, 0x03, r, g, b, 0x00, 0xEF };
    ok = writeBlePacket(rgbCmd, sizeof(rgbCmd)) && ok;
  }

  return ok;
}

inline bool isBleTargetIp(const String& ip) {
  return ip == "0.0.0.1" || ip == "127.0.0.1";
}

// =========================================================================
// Standart WiZ UDP Fonksiyonları
// =========================================================================
inline int slotIndex(const String& id) {
  if (id.startsWith("lamp")) {
    int n = id.substring(4).toInt();
    if (n >= 1 && n <= 8) return n - 1;
  }
  return 0;
}

inline String resolveOwnerUid() {
  #ifdef WIZ_HOME_UID
    if (strlen(WIZ_HOME_UID) > 0) return String(WIZ_HOME_UID);
  #endif
  return String("");
}

inline bool sendUdpRaw(const String& ipStr, const String& payload, String& responseOut, uint32_t timeoutMs = 250) {
  if (!udpInitialized) {
    wizUdp.begin(WIZ_PORT);
    udpInitialized = true;
  }
  IPAddress targetIp;
  if (!targetIp.fromString(ipStr)) return false;

  while (wizUdp.parsePacket() > 0) {
    wizUdp.flush();
  }

  if (!wizUdp.beginPacket(targetIp, WIZ_PORT)) return false;
  wizUdp.write((const uint8_t*)payload.c_str(), payload.length());
  if (!wizUdp.endPacket()) return false;

  uint32_t start = millis();
  while (millis() - start < timeoutMs) {
    int packetSize = wizUdp.parsePacket();
    if (packetSize > 0) {
      char buf[512];
      int len = wizUdp.read(buf, sizeof(buf) - 1);
      if (len > 0) {
        buf[len] = '\0';
        responseOut = String(buf);
        return true;
      }
    }
    delay(5);
  }
  return false;
}

inline bool queryPilot(const String& ip, JsonDocument& pilotDoc) {
  String resp;
  if (!sendUdpRaw(ip, "{\"method\":\"getPilot\",\"params\":{}}", resp, 220)) {
    return false;
  }
  if (deserializeJson(pilotDoc, resp)) return false;
  return !pilotDoc["result"].isNull();
}

inline bool applySetPilot(const String& ip, JsonObjectConst params) {
  JsonDocument cmdDoc;
  cmdDoc["method"] = "setPilot";
  JsonObject p = cmdDoc["params"].to<JsonObject>();
  for (JsonPairConst kv : params) {
    p[kv.key()] = kv.value();
  }
  String payload;
  serializeJson(cmdDoc, payload);

  String resp;
  if (!sendUdpRaw(ip, payload, resp, 250)) return false;

  JsonDocument respDoc;
  if (deserializeJson(respDoc, resp)) return false;
  return respDoc["result"]["success"] == true;
}

inline void sanitizeLightParams(JsonObject target, JsonObjectConst src) {
  if (!src["state"].isNull()) {
    target["state"] = (bool)src["state"];
  }
  if (!src["dimming"].isNull()) {
    int dim = (int)src["dimming"];
    if (dim >= 10 && dim <= 100) target["dimming"] = dim;
  }
  bool hasRgb = !src["r"].isNull() && !src["g"].isNull() && !src["b"].isNull();
  if (hasRgb) {
    int r = (int)src["r"], g = (int)src["g"], b = (int)src["b"];
    if (r >= 0 && r <= 255 && g >= 0 && g <= 255 && b >= 0 && b <= 255) {
      target["r"] = r;
      target["g"] = g;
      target["b"] = b;
    }
  } else if (!src["temp"].isNull()) {
    int temp = (int)src["temp"];
    if (temp >= 2200 && temp <= 6500) target["temp"] = temp;
  }
}

inline void pollCycleOnce() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (ESP.getFreeHeap() < 22000) return;
  if (!firebaseEnsureAuth()) return;

  String uid = resolveOwnerUid();
  if (uid.length() == 0) return;

  WiFiClientSecure client;
  client.setInsecure();
  client.setHandshakeTimeout(4);
  HTTPClient https;
  https.setConnectTimeout(2500);
  https.setTimeout(3500);

  String homeUrl = String("https://") + FIREBASE_HOST + "/wizHomes/" + uid + ".json?auth=" + firebaseIdToken;
  if (!https.begin(client, homeUrl)) return;

  int code = https.GET();
  if (code != HTTP_CODE_OK) {
    https.end();
    return;
  }
  String body = https.getString();
  https.end();

  JsonDocument homeDoc;
  if (body.length() > 0 && body != "null") {
    if (deserializeJson(homeDoc, body)) return;
  }

  JsonObject lightsConfig  = homeDoc["config"]["lights"].as<JsonObject>();
  JsonObject commandsObj   = homeDoc["commands"].as<JsonObject>();
  JsonObject prevStatusObj = homeDoc["status"]["lights"].as<JsonObject>();

  uint32_t nowMs = millis();

  // Köprü lastSeen güncellemesi
  String bridgeUrl = String("https://") + FIREBASE_HOST + "/wizHomes/" + uid + "/status/bridge.json?auth=" + firebaseIdToken;
  if (https.begin(client, bridgeUrl)) {
    https.addHeader("Content-Type", "application/json");
    https.PATCH("{\"lastSeen\":{\".sv\":\"timestamp\"}}");
    https.end();
  }

  if (lightsConfig.isNull() || lightsConfig.size() == 0) return;

  for (JsonPair kv : lightsConfig) {
    String lampId = kv.key().c_str();
    JsonObject cfg = kv.value().as<JsonObject>();
    String ip = cfg["ip"] | "";
    if (ip.length() == 0) continue;

    int idx = slotIndex(lampId);
    JsonObject cmd = commandsObj[lampId].as<JsonObject>();
    JsonObject prevLightStatus = prevStatusObj[lampId].as<JsonObject>();
    String cmdId = cmd["id"] | "";
    bool isBle = isBleTargetIp(ip);

    // =====================================================================
    // AÇILIŞ / RESET SENKRONİZASYONU (Eski Konumu Koruma):
    // ESP reset attığında veya yeniden açıldığında Firebase'de kalan eski
    // 'off' komutunu tekrar uygulayıp ışıkları söndürmez!
    // WiZ ampullerin gerçek durumunu okur; BLE şeridi ise son kayıtlı
    // konumuna (açıksa açık) geri getirir.
    // =====================================================================
    if (!trackers[idx].bootSynced) {
      trackers[idx].bootSynced = true;
      trackers[idx].lastCmdId = cmdId;
      trackers[idx].lastCmdStatus = prevLightStatus["commandStatus"] | "applied";

      if (isBle && !prevLightStatus.isNull()) {
        if (!prevLightStatus["state"].isNull()) {
          trackers[idx].bleLastState = (bool)prevLightStatus["state"];
        }
        if (!prevLightStatus["dimming"].isNull()) {
          trackers[idx].bleLastDim = constrain((int)prevLightStatus["dimming"], 10, 100);
        }
        if (trackers[idx].bleLastState) {
          Serial.printf("[WizBridge] Boot restore BLE %s -> ACIK (dim=%d)\n",
                        lampId.c_str(), trackers[idx].bleLastDim);
          applyBleCommand(prevLightStatus, idx);
        }
      }
      Serial.printf("[WizBridge] Boot sync %s (%s): eski cmdId=%s atlandi, mevcut durum korunuyor.\n",
                    lampId.c_str(), ip.c_str(), cmdId.c_str());
    }

    bool hasNewCommand = cmdId.length() > 0 && cmdId != trackers[idx].lastCmdId;
    bool needsPeriodicRefresh = (trackers[idx].lastReportMs == 0) || ((nowMs - trackers[idx].lastReportMs) >= WIZ_STATUS_REFRESH_MS);

    if (!hasNewCommand && !needsPeriodicRefresh) continue;

    bool setAttempted = false;
    bool setSucceeded = false;

    if (hasNewCommand) {
      JsonObjectConst params = cmd["params"].as<JsonObjectConst>();
      if (params.isNull() || params["state"].isNull()) {
        trackers[idx].lastCmdStatus = "rejected";
      } else {
        setAttempted = true;
        if (isBle) {
          setSucceeded = applyBleCommand(params, idx);
        } else {
          setSucceeded = applySetPilot(ip, params);
          if (!setSucceeded) {
            delay(40);
            setSucceeded = applySetPilot(ip, params);
          }
        }
        trackers[idx].lastCmdStatus = setSucceeded ? "applied" : "no_response";
        Serial.printf("[WizBridge] %s (%s) cmd=%s -> %s\n",
                      lampId.c_str(), ip.c_str(), cmdId.c_str(),
                      trackers[idx].lastCmdStatus.c_str());
      }
      trackers[idx].lastCmdId = cmdId;
    }

    JsonDocument pilotDoc;
    bool online = false;
    if (isBle) {
      online = setSucceeded ? true : connectBleLed();
    } else {
      online = (!setAttempted || setSucceeded) ? queryPilot(ip, pilotDoc) : false;
      if (setSucceeded && !online) online = true;
    }

    JsonDocument lightReportDoc;
    JsonObject lightReport = lightReportDoc.to<JsonObject>();
    lightReport["ip"] = ip;
    lightReport["online"] = online;
    lightReport["reportedAt"][".sv"] = "timestamp";

    if (cmdId.length() > 0) {
      lightReport["lastCommandId"] = cmdId;
      lightReport["commandStatus"] = trackers[idx].lastCmdStatus.length() > 0
          ? trackers[idx].lastCmdStatus
          : (online ? "applied" : "no_response");
    }

    if (isBle) {
      lightReport["state"] = trackers[idx].bleLastState;
      lightReport["dimming"] = trackers[idx].bleLastDim;
      if (setSucceeded && !cmd["params"].isNull()) {
        sanitizeLightParams(lightReport, cmd["params"].as<JsonObjectConst>());
      } else if (!prevLightStatus.isNull()) {
        sanitizeLightParams(lightReport, prevLightStatus);
        lightReport["state"] = trackers[idx].bleLastState;
      }
    } else {
      if (online && !pilotDoc["result"].isNull()) {
        sanitizeLightParams(lightReport, pilotDoc["result"].as<JsonObjectConst>());
      } else if (setSucceeded && !cmd["params"].isNull()) {
        sanitizeLightParams(lightReport, cmd["params"].as<JsonObjectConst>());
      } else if (!prevLightStatus.isNull()) {
        sanitizeLightParams(lightReport, prevLightStatus);
      }
    }

    String lightPayload;
    serializeJson(lightReportDoc, lightPayload);

    String lightUrl = String("https://") + FIREBASE_HOST + "/wizHomes/" + uid + "/status/lights/" + lampId + ".json?auth=" + firebaseIdToken;
    if (https.begin(client, lightUrl)) {
      https.addHeader("Content-Type", "application/json");
      https.PUT(lightPayload);
      https.end();
    }

    trackers[idx].lastReportMs = nowMs;
  }
}

inline void tick() {
  if (millis() - lastWizPollMs >= WIZ_POLL_MS) {
    lastWizPollMs = millis();
    pollCycleOnce();
  }
}

inline void begin() {
  initSslMutex();
}

} // namespace WizBridge
