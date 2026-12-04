#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <ArduinoJson.h>
#include <math.h>
#include <Adafruit_SHT31.h>
#include <Fonts/FreeSans9pt7b.h>
#include <WebServer.h>

#if defined(ESP8266)
  #include <ESP8266WiFi.h>
  #include <WiFiClientSecure.h>
  #include <ESP8266HTTPClient.h>
#elif defined(ESP32)
  #include <WiFi.h>
  #include <WiFiClientSecure.h>
  #include <HTTPClient.h>
#endif

// ==== WIFI & FIREBASE ====
#include "ThermostatSecrets.h"
#include "NetworkRecoveryLogic.h"
#include "LoopWatchdog.h"
#include "ConnectivityRecovery.h"
#include "ScheduleLogic.h"
#include <esp_system.h>
#include "WizBridge.h"

#define FIREBASE_HOST   "termometer-4b9d6-default-rtdb.europe-west1.firebasedatabase.app"

// ==== Sıcaklık durumu (hava) enum (Arduino auto-prototype için en üstte tanımlandı) ====
enum Weather { SUNNY, CLOUDY, RAINY };
Weather weather = RAINY;

// ==== OPENWEATHERMAP ====
const char* OWM_CITY    = "Ankara";

// ==== FIREBASE AUTH ====
String firebaseIdToken = "";
String firebaseLocalId = "";
uint32_t firebaseLastLoginMs = 0;
const uint32_t FIREBASE_RELOGIN_MS = 50UL * 60UL * 1000UL;
const uint32_t NETWORK_RETRY_MS = 30000;
static NetworkRecoveryLogic::RetryGate firebaseLoginRetry, wifiRetry;
static bool wifiWasConnected = false;
static uint32_t networkStatsMs = 0;

// ==== LOCAL LAN WEBSERVER (Port 80) ====
WebServer server(80);

// ==== OLED ====
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDR 0x3C
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

// ==== Global dikey ofset (px) ====
const int Y_OFFSET = 8;

// ==== ESP32-C3 I2C pinleri ====
#define I2C_SDA 5
#define I2C_SCL 6

// ==== NTP (GMT+3) ====
WiFiUDP ntpUDP;
WiFiUDP wolUDP;
NTPClient timeClient(ntpUDP, "pool.ntp.org", 3 * 3600, 60000);

// ==== WAKE-ON-LAN ====
const uint8_t PC_MAC[6] = { 0x10, 0x7C, 0x61, 0x5E, 0x8E, 0x44 };
const uint16_t WOL_PORT = 9;

// ==== SHT30 ====
Adafruit_SHT31 sht30 = Adafruit_SHT31();

// ==== Quiet Hours (gece modu) ====
const uint8_t QUIET_START = 21;
const uint8_t QUIET_END   = 9;

const int  BUILTIN_LED_PIN  = 8;
const bool LED_ACTIVE_HIGH  = false;

// ==== Ekran verileri ====
String timeStr = "17:00";
float  inTempF = 23.0;
int    inTempI = 23;
int    inTempD = 0;
int    inHum   = 60;
int    outTemp = 18;
bool   owmIconValid = false;
bool   isHeating = false;

String deviceMode = "off";   // "on" | "off" | "manual"
float  targetTemp = 24.0;

// Hava durumu asistanı şalterleri (Firebase / Uygulama senkronlu)
bool  optStartEnabled  = false;
bool  frostProtEnabled = true;
float frostProtTemp    = 12.0f;
bool  warmAutoOff      = false;

// ==== RESET TANILAMA & LOGLAMA ====
bool bootResetLogged = false;
uint32_t lastResetLogAttemptMs = 0;

const char* getResetReasonName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "PowerOn (İlk Açılış)";
    case ESP_RST_SW:        return "Software (ConnectivityRecovery / ESP.restart)";
    case ESP_RST_PANIC:     return "Panic / Exception (RAM Yetmezliği veya Çökme)";
    case ESP_RST_INT_WDT:   return "Interrupt Watchdog (Kilitlenme)";
    case ESP_RST_TASK_WDT:  return "Task Watchdog (Loop 120sn Takıldı)";
    case ESP_RST_WDT:       return "Other Watchdog";
    case ESP_RST_BROWNOUT:  return "Brownout (Adaptör / Voltaj Düşmesi)";
    default:                return "Unknown";
  }
}

bool g_oledOn = true;
void oledPower(bool on) {
  if (on && !g_oledOn) { display.ssd1306_command(SSD1306_DISPLAYON); g_oledOn = true; }
  else if (!on && g_oledOn) { display.ssd1306_command(SSD1306_DISPLAYOFF); g_oledOn = false; }
}
bool isQuietHour(int hh) {
  if (QUIET_START < QUIET_END) return (hh >= QUIET_START && hh < QUIET_END);
  return (hh >= QUIET_START || hh < QUIET_END);
}

// ==== HTTP helpers (SSL Kilitli) ====
bool httpsGET(const String& url, String& payload) {
  payload = "";
  if (WiFi.status() != WL_CONNECTED) return false;
  SslLockGuard lock;
  if (!lock.acquired()) return false;
  if (ESP.getFreeHeap() < 36000) {
    Serial.printf("[MEM] Skip HTTPS GET, low heap=%u\n", (unsigned)ESP.getFreeHeap());
    return false;
  }
  WiFiClientSecure client; client.setHandshakeTimeout(5); client.setInsecure();
  HTTPClient https;
  https.setConnectTimeout(3000);
  https.setTimeout(5000);
  if (!https.begin(client, url)) return false;
  int code = https.GET();
  if (code == HTTP_CODE_OK) { payload = https.getString(); https.end(); return true; }
  Serial.printf("[HTTPS] GET %d\n", code);
  https.end(); return false;
}

bool httpsPATCH(const String& url, const String& body) {
  if (WiFi.status() != WL_CONNECTED) return false;
  SslLockGuard lock;
  if (!lock.acquired()) return false;
  if (ESP.getFreeHeap() < 36000) {
    Serial.printf("[MEM] Skip HTTPS PATCH, low heap=%u\n", (unsigned)ESP.getFreeHeap());
    return false;
  }
  WiFiClientSecure client; client.setHandshakeTimeout(5); client.setInsecure();
  HTTPClient https;
  https.setConnectTimeout(3000);
  https.setTimeout(5000);
  if (!https.begin(client, url)) return false;
  https.addHeader("Content-Type", "application/json");
  int code = https.PATCH(body);
  if (code == HTTP_CODE_OK || code == HTTP_CODE_NO_CONTENT) { https.end(); return true; }
  Serial.printf("[HTTPS] PATCH %d\n", code);
  https.end(); return false;
}

bool firebaseLogin() {
  if (WiFi.status() != WL_CONNECTED) return false;
  if (!firebaseLoginRetry.take(millis(), NETWORK_RETRY_MS)) return false;
  SslLockGuard lock;
  if (!lock.acquired() || ESP.getFreeHeap() < 36000) return false;

  WiFiClientSecure client;
  client.setHandshakeTimeout(5);
  client.setInsecure();
  HTTPClient https;
  https.setConnectTimeout(3000);
  https.setTimeout(5000);

  String url = String("https://identitytoolkit.googleapis.com/v1/accounts:signInWithPassword?key=") + FIREBASE_API_KEY;
  if (!https.begin(client, url)) return false;
  https.addHeader("Content-Type", "application/json");

  JsonDocument requestDoc;
  requestDoc["email"] = FIREBASE_EMAIL;
  requestDoc["password"] = FIREBASE_PASSWORD;
  requestDoc["returnSecureToken"] = true;
  String requestBody;
  serializeJson(requestDoc, requestBody);

  int code = https.POST(requestBody);
  String response = https.getString();
  https.end();

  if (code != HTTP_CODE_OK) {
    firebaseIdToken = "";
    return false;
  }

  JsonDocument responseDoc;
  if (deserializeJson(responseDoc, response) || responseDoc["idToken"].isNull()) {
    firebaseIdToken = "";
    return false;
  }

  firebaseIdToken = responseDoc["idToken"].as<String>();
  if (!responseDoc["localId"].isNull()) {
    firebaseLocalId = responseDoc["localId"].as<String>();
  }
  firebaseLastLoginMs = millis();
  Serial.println("[AUTH] Firebase login OK");
  return true;
}

bool firebaseEnsureAuth() {
  bool missing = firebaseIdToken.length() == 0;
  bool due = !missing && (uint32_t)(millis() - firebaseLastLoginMs) >= FIREBASE_RELOGIN_MS;
  if (missing || due) return firebaseLogin();
  return true;
}

// Açılışta reset sebebini ve RAM durumunu Firebase'e kaydeder
void logBootResetToFirebase() {
  if (bootResetLogged || WiFi.status() != WL_CONNECTED || !firebaseEnsureAuth()) return;
  if (millis() - lastResetLogAttemptMs < 15000) return;
  lastResetLogAttemptMs = millis();

  uint32_t epoch = timeClient.getEpochTime();
  if (epoch < 1704067200) return;
  if (ESP.getFreeHeap() < 40000) return;

  time_t t = epoch;
  struct tm *tmx = gmtime(&t);
  char timeStrBuf[25];
  sprintf(timeStrBuf, "%04d-%02d-%02d %02d:%02d:%02d",
          tmx->tm_year + 1900, tmx->tm_mon + 1, tmx->tm_mday,
          tmx->tm_hour, tmx->tm_min, tmx->tm_sec);

  esp_reset_reason_t reason = esp_reset_reason();
  JsonDocument doc;
  doc["time"] = timeStrBuf;
  doc["epoch"] = epoch;
  doc["reasonCode"] = (int)reason;
  doc["reason"] = getResetReasonName(reason);
  doc["recoveryUsed"] = ConnectivityRecovery::policy.used;
  doc["freeHeapAtBoot"] = ESP.getFreeHeap();
  doc["minFreeHeap"] = ESP.getMinFreeHeap();

  String body;
  serializeJson(doc, body);

  String statusUrl = String("https://") + FIREBASE_HOST + "/devices/device1/lastReset.json?auth=" + firebaseIdToken;
  httpsPATCH(statusUrl, body);

  SslLockGuard lock;
  if (!lock.acquired()) return;
  WiFiClientSecure client; client.setInsecure(); client.setHandshakeTimeout(5);
  HTTPClient https;
  String logUrl = String("https://") + FIREBASE_HOST + "/devices/device1/resetLogs.json?auth=" + firebaseIdToken;
  if (https.begin(client, logUrl)) {
    https.addHeader("Content-Type", "application/json");
    int code = https.POST(body);
    if (code == HTTP_CODE_OK) {
      bootResetLogged = true;
      Serial.println("[BOOT] Reset log saved to Firebase");
    }
    https.end();
  }
}

bool sendWakeOnLan() {
  if (WiFi.status() != WL_CONNECTED) return false;
  uint8_t packet[102];
  memset(packet, 0xFF, 6);
  for (uint8_t i = 0; i < 16; i++) {
    memcpy(packet + 6 + (i * 6), PC_MAC, 6);
  }

  IPAddress localIp = WiFi.localIP();
  IPAddress subnet = WiFi.subnetMask();
  IPAddress broadcastIp;
  for (uint8_t i = 0; i < 4; i++) {
    broadcastIp[i] = localIp[i] | (uint8_t)(~subnet[i]);
  }

  bool sent = true;
  for (uint8_t attempt = 0; attempt < 3; attempt++) {
    if (!wolUDP.beginPacket(broadcastIp, WOL_PORT)) { sent = false; continue; }
    wolUDP.write(packet, sizeof(packet));
    if (!wolUDP.endPacket()) sent = false;
    delay(120);
  }
  return sent;
}

bool fbCompleteWakeCommand(bool sent, uint32_t epoch) {
  if (!firebaseEnsureAuth()) return false;
  String url = String("https://") + FIREBASE_HOST + "/devices/device1/commands/wakePc.json?auth=" + firebaseIdToken;
  String body = String("{\"requested\":false,") + "\"status\":\"" + (sent ? "sent" : "failed") + "\",\"handledAt\":" + String(epoch) + "}";
  return httpsPATCH(url, body);
}

const uint32_t WAKE_POLL_MS = 30000;
uint32_t lastWakePoll = 0;

void pollWakeCommand() {
  uint32_t now = millis();
  if (now - lastWakePoll < WAKE_POLL_MS) return;
  lastWakePoll = now;
  if (WiFi.status() != WL_CONNECTED || !firebaseEnsureAuth()) return;

  String url = String("https://") + FIREBASE_HOST + "/devices/device1/commands/wakePc.json?auth=" + firebaseIdToken;
  String payload;
  if (!httpsGET(url, payload)) return;

  JsonDocument doc;
  if (deserializeJson(doc, payload)) return;
  bool requested = doc["requested"] | false;
  if (!requested) return;

  bool sent = sendWakeOnLan();
  fbCompleteWakeCommand(sent, timeClient.getEpochTime());
}

#include "HeatingController.h"

// ==== Yerel Ağ (LAN) Web Server Endpoints ====
void setupLocalWebServer() {
  server.on("/status", HTTP_GET, []() {
    JsonDocument doc;
    doc["currentTemperature"] = inTempF;
    doc["currentHumidity"] = inHum;
    doc["targetTemperature"] = targetTemp;
    doc["mode"] = deviceMode;
    doc["isHeating"] = isHeating;
    doc["outdoorTemperature"] = outTemp;
    doc["uptimeSec"] = millis() / 1000;
    doc["freeHeap"] = ESP.getFreeHeap();
    doc["minFreeHeap"] = ESP.getMinFreeHeap();
    doc["lastResetReason"] = getResetReasonName(esp_reset_reason());
    doc["recoveryResetsUsed"] = ConnectivityRecovery::policy.used;
    String output;
    serializeJson(doc, output);
    server.send(200, "application/json", output);
  });

  server.on("/control", HTTP_POST, []() {
    if (!server.hasArg("plain")) {
      server.send(400, "application/json", "{\"error\":\"bad_request\"}");
      return;
    }
    JsonDocument doc;
    if (deserializeJson(doc, server.arg("plain"))) {
      server.send(400, "application/json", "{\"error\":\"invalid_json\"}");
      return;
    }

    String newMode = doc["mode"] | "";
    float newTarget = doc["targetTemperature"] | -1.0f;

    if (newMode.length() > 0) {
      if (newMode == "heating_on") newMode = "on";
      if (newMode == "heating_off") newMode = "off";
      if (newMode == "on" || newMode == "off" || newMode == "manual") {
        heatingApplySchedule(newMode, newTarget > 0 ? newTarget : targetTemp);
      }
    } else if (newTarget > 0) {
      heatingApplySchedule(deviceMode, newTarget);
    }

    server.send(200, "application/json", "{\"status\":\"ok\"}");
  });

  server.on("/wake-pc", HTTP_POST, []() {
    bool sent = sendWakeOnLan();
    server.send(sent ? 200 : 500, "application/json", sent ? "{\"status\":\"sent\"}" : "{\"status\":\"fail\"}");
  });

  server.begin();
}

bool fbUpdateTempHum(float tempC, int hum, uint32_t epoch) {
  String url = "https://" + String(FIREBASE_HOST) + "/devices/device1.json?auth=" + firebaseIdToken;
  String body = String("{\"currentTemperature\":") + String(tempC,1) +
                ",\"currentHumidity\":" + String(hum) +
                ",\"updatedAt\":" + String(epoch) + "}";
  return httpsPATCH(url, body);
}

bool fbLogTempHum(float tempC, int hum, uint32_t epoch) {
  time_t t = epoch;
  struct tm *tmx = gmtime(&t);
  char dateBuf[11], timeBuf[9];
  sprintf(dateBuf, "%04d-%02d-%02d", tmx->tm_year+1900, tmx->tm_mon+1, tmx->tm_mday);
  sprintf(timeBuf, "%02d:%02d:%02d", tmx->tm_hour, tmx->tm_min, tmx->tm_sec);

  String url = "https://" + String(FIREBASE_HOST) + "/log/" + String(dateBuf) + "/" + String(timeBuf) + ".json?auth=" + firebaseIdToken;
  String body = String("{\"temperature\":") + String(tempC,1) +
                ",\"humidity\":" + String(hum) + "}";
  return httpsPATCH(url, body);
}

bool fbApplySchedule(const String& mode, float target, uint32_t epoch) {
  (void)epoch;
  return heatingApplySchedule(mode, target);
}

const uint32_t DEVICE_POLL_MS = 3000;
uint32_t lastDevicePoll = 0;

void pollDeviceSnapshot() {
  uint32_t now = millis();
  if (now - lastDevicePoll < DEVICE_POLL_MS) return;
  lastDevicePoll = now;
  if (WiFi.status() == WL_CONNECTED) heatingPollControl();
}

// Hava Durumu Asistanı ayarlarını buluttan çek
void pollWeatherAssistantConfig() {
  if (WiFi.status() != WL_CONNECTED || !firebaseEnsureAuth()) return;
  String url = "https://" + String(FIREBASE_HOST) + "/devices/device1/weatherAssistant.json?auth=" + firebaseIdToken;
  String payload;
  if (!httpsGET(url, payload)) return;
  JsonDocument doc;
  if (deserializeJson(doc, payload)) return;
  if (!doc.isNull()) {
    optStartEnabled  = doc["optimumStartEnabled"] | false;
    frostProtEnabled = doc["frostProtectionEnabled"] | true;
    frostProtTemp    = doc["frostProtectionTemp"] | 12.0f;
    warmAutoOff      = doc["warmWeatherAutoOff"] | false;
  }
}

void thermostatDecideAndPush(float currentTemp) {
  bool modeOn = (deviceMode == "on");

  if (warmAutoOff && outTemp >= 20) {
    modeOn = false;
  }

  if (frostProtEnabled && currentTemp <= frostProtTemp) {
    modeOn = true;
  }

  isHeating = HeatingFeedbackLogic::decide(modeOn,
    heatingSensorReady() && heatingControlReady(), targetTemp, currentTemp, isHeating);
}

void drawDegreeSmallHollow(int x, int y){ display.drawCircle(x, y, 2, SSD1306_WHITE); }

void drawHeatingIcon() {
  if (!(deviceMode == "on" && isHeating)) return;
  display.setFont();
  display.setTextSize(1);
  display.setCursor(110, 35);
  display.print("ON");
}

void drawSun(int cx, int cy, int r=5) {
  display.fillCircle(cx, cy, r, SSD1306_WHITE);
  for (int i = 0; i < 12; i++) {
    float a = i * 30.0f * 3.14159f / 180.0f;
    int x1 = cx + (int)((r + 1) * cosf(a));
    int y1 = cy + (int)((r + 1) * sinf(a));
    int x2 = cx + (int)((r + 5) * cosf(a));
    int y2 = cy + (int)((r + 5) * sinf(a));
    display.drawLine(x1, y1, x2, y2, SSD1306_WHITE);
  }
}
void drawCloud(int x, int y, int w=26, int h=9) {
  display.fillCircle(x + w*0.25, y,   h/2, SSD1306_WHITE);
  display.fillCircle(x + w*0.50, y-2, h/2 + 1, SSD1306_WHITE);
  display.fillCircle(x + w*0.75, y,   h/2, SSD1306_WHITE);
  display.fillRoundRect(x, y, w, h/2 + 2, 2, SSD1306_WHITE);
}
void drawRain(int x, int y, int w=26, int h=9) {
  drawCloud(x, y, w, h);
  int startX = x + 3;
  for (int i = 0; i < 3; i++) {
    int lx = startX + i * (w / 4);
    display.drawLine(lx, y + h/2 + 2, lx - 1, y + h/2 + 7, SSD1306_WHITE);
  }
}
void drawWeatherIcon(enum Weather w, int cx, int cy) {
  switch (w) {
    case SUNNY:  drawSun(cx, cy, 5); break;
    case CLOUDY: drawCloud(cx-13, cy-4, 26, 9); break;
    case RAINY:  drawRain(cx-13, cy-4, 26, 9); break;
  }
}
void drawHeader() {
  display.setFont(); display.setTextSize(1);
  display.setCursor(0, 0 + Y_OFFSET); display.print(timeStr);
  if (owmIconValid) drawWeatherIcon(weather, 64, 12 + Y_OFFSET);
  if (WiFi.status() == WL_CONNECTED) {
    String outTxt = String(outTemp);
    const int rightEdge = 110;
    int16_t x1,y1; uint16_t w,h; display.getTextBounds(outTxt,0,0,&x1,&y1,&w,&h);
    display.setCursor(rightEdge - w, 0 + Y_OFFSET); display.print(outTxt);
    drawDegreeSmallHollow((rightEdge - w) + w + 3, 2 + Y_OFFSET);
  }
}
void drawBody() {
  const uint8_t IN_SIZE=3, HUM_SIZE=3; const int CHAR_H=8; int yTop=35+Y_OFFSET;

  display.setFont(); display.setTextSize(IN_SIZE);
  int xLeft=2; display.setCursor(xLeft,yTop); display.print(inTempI);
  int16_t x1,y1; uint16_t wI,hI; display.getTextBounds(String(inTempI),0,0,&x1,&y1,&wI,&hI);

  String fracTxt = "." + String(inTempD);
  int fracX = xLeft + wI + 3;

  display.setFont(&FreeSans9pt7b); display.setTextSize(1);
  int16_t fx,fy; uint16_t fw,fh; display.getTextBounds(fracTxt,0,0,&fx,&fy,&fw,&fh);

  int targetBottom = yTop + IN_SIZE * CHAR_H;
  int fracY = targetBottom - (fy + fh) - 3;
  display.setCursor(fracX, fracY); display.print(fracTxt);

  int degX = fracX + fw / 2;
  int degY = fracY - 22;
  drawDegreeSmallHollow(degX, degY);

  display.setFont(); display.setTextSize(HUM_SIZE);
  String humTxt = "%" + String(inHum);
  int16_t bx,by; uint16_t bw,bh; display.getTextBounds(humTxt,0,0,&bx,&by,&bw,&bh);
  int xRight = 125; display.setCursor(xRight - bw, yTop); display.print(humTxt);
}
void drawScreen() {
  display.clearDisplay();
  drawHeader();
  drawBody();
  drawHeatingIcon();
  display.display();
}

bool fetchOpenWeather(int &tempOut, enum Weather &wOut) {
  if (strlen(OWM_API_KEY) < 8) return false;
  String url = "https://api.openweathermap.org/data/2.5/weather?q=" + String(OWM_CITY) +
               "&appid=" + String(OWM_API_KEY) + "&units=metric&lang=tr";
  String payload; if (!httpsGET(url, payload)) return false;
  JsonDocument doc; if (deserializeJson(doc, payload)) return false;
  if (doc["cod"].isNull() == false && doc["cod"].as<int>() != 200) return false;
  if (doc["main"]["temp"].isNull()) return false;
  int t = (int)roundf(doc["main"]["temp"].as<float>());
  String icon = doc["weather"][0]["icon"] | "";
  enum Weather wMap = CLOUDY;
  if (icon.startsWith("01")) wMap = SUNNY;
  else if (icon.startsWith("09") || icon.startsWith("10") || icon.startsWith("11") || icon.startsWith("13")) wMap = RAINY;
  else wMap = CLOUDY;
  tempOut = t; wOut = wMap; return true;
}

const uint32_t SCHEDULE_POLL_MS = 20000;
const uint32_t SCHEDULE_RETRY_MS = 5000;
uint32_t lastSchedulePoll = 0;
bool schedulePollEverRan = false;

static const int SCHEDULE_FIRED_BUF_SIZE = 24;
struct FiredKey { String key; uint32_t ts; };
FiredKey firedBuf[SCHEDULE_FIRED_BUF_SIZE];
bool wasRecentlyFired(const String& key, uint32_t now) {
  for (int i = 0; i < SCHEDULE_FIRED_BUF_SIZE; i++) {
    if (firedBuf[i].key == key && (uint32_t)(now - firedBuf[i].ts) < 90000000UL) return true;
  }
  return false;
}
void markFired(const String& key, uint32_t now) {
  int idx = 0; uint32_t oldestAge = 0;
  for (int i = 0; i < SCHEDULE_FIRED_BUF_SIZE; i++) {
    if (firedBuf[i].key.length() == 0 || firedBuf[i].key == key) { idx = i; break; }
    uint32_t age = (uint32_t)(now - firedBuf[i].ts);
    if (age >= oldestAge) { oldestAge = age; idx = i; }
  }
  firedBuf[idx].key = key; firedBuf[idx].ts = now;
}

bool isToday(const String& isoDate, int y, int m, int d) {
  if (isoDate.length() < 10) return false;
  int yy = isoDate.substring(0,4).toInt();
  int mm = isoDate.substring(5,7).toInt();
  int dd = isoDate.substring(8,10).toInt();
  return (yy==y && mm==m && dd==d);
}

void ymdFromEpoch(uint32_t epoch, int gmtOffsetSec, int &Y, int &M, int &D, int &dow) {
  time_t t = epoch + gmtOffsetSec;
  struct tm *tmx = gmtime(&t);
  Y = tmx->tm_year + 1900; M = tmx->tm_mon + 1; D = tmx->tm_mday;
  dow = tmx->tm_wday;
}
int dowFromTm(int tm_wday) {
  int map[7] = {7,1,2,3,4,5,6};
  return map[tm_wday % 7];
}

struct PendingScheduleAction {
  bool has = false;
  String mode;
  float target = 21.0f;
  String key;
};

static bool entryExcludedOnDate(JsonObject e, const char* dateStr) {
  JsonVariant exVar = e["excludedDates"];
  if (exVar.is<JsonArray>()) {
    for (JsonVariant date : exVar.as<JsonArray>()) {
      if (date.as<String>() == dateStr) return true;
    }
  } else if (exVar.is<JsonObject>()) {
    for (JsonPair kv : exVar.as<JsonObject>()) {
      if (kv.value().as<String>() == dateStr) return true;
    }
  }
  return false;
}

static bool entryMatchesDay(const String& repeat, int eDOW, const String& specDate,
                            int Y, int M, int D, int dow, const char* dateStr, JsonObject e) {
  if (entryExcludedOnDate(e, dateStr)) return false;
  if (repeat == "daily") return true;
  if (repeat == "weekly") return dow == eDOW;
  if (repeat == "once") return isToday(specDate, Y, M, D);
  return false;
}

void pollSchedulesAndApply() {
  uint32_t nowMs = millis();
  if (schedulePollEverRan && (uint32_t)(nowMs - lastSchedulePoll) < SCHEDULE_POLL_MS) return;

  if (WiFi.status() != WL_CONNECTED || deviceMode == "manual") return;
  uint32_t epoch = timeClient.getEpochTime();
  if (epoch < 1704067200UL) return;
  if (!firebaseEnsureAuth()) return;

  schedulePollEverRan = true;
  lastSchedulePoll = nowMs;

  int Y, M, D, tmw;
  ymdFromEpoch(epoch, 0, Y, M, D, tmw);
  int dow = dowFromTm(tmw);

  int pY, pM, pD, pTmw;
  ymdFromEpoch(epoch - 86400UL, 0, pY, pM, pD, pTmw);
  int pDow = dowFromTm(pTmw);

  int nY, nM, nD, nTmw;
  ymdFromEpoch(epoch + 86400UL, 0, nY, nM, nD, nTmw);
  int nDow = dowFromTm(nTmw);

  char todayStr[11], prevStr[11], nextStr[11];
  snprintf(todayStr, sizeof(todayStr), "%04d-%02d-%02d", Y, M, D);
  snprintf(prevStr, sizeof(prevStr), "%04d-%02d-%02d", pY, pM, pD);
  snprintf(nextStr, sizeof(nextStr), "%04d-%02d-%02d", nY, nM, nD);

  int hh = timeClient.getHours();
  int mm = timeClient.getMinutes();
  int nowMin = hh * 60 + mm;

  PendingScheduleAction pendingStart;
  PendingScheduleAction pendingEnd;
  bool anyActiveNow = false;
  bool fetchOk = false;

  // Scope payload + JsonDocument so heap is freed BEFORE TLS PUT in fbApplySchedule()
  {
    String url = "https://" + String(FIREBASE_HOST) + "/schedules.json?auth=" + firebaseIdToken;
    String payload;
    if (!httpsGET(url, payload)) {
      lastSchedulePoll = nowMs - SCHEDULE_POLL_MS + SCHEDULE_RETRY_MS;
      return;
    }
    fetchOk = true;

    if (payload.length() > 0 && payload != "null") {
      JsonDocument doc;
      if (!deserializeJson(doc, payload) && doc.is<JsonObject>()) {
        auto processEntry = [&](const String& schedId, const String& fallbackIdx, JsonObject e) {
          bool en = e["isEnabled"].isNull() ? true : e["isEnabled"].as<bool>();
          if (!en) return;

          String mode = e["mode"] | "heating_on";
          String repeat = e["repeat"] | "once";
          float target = e["targetTemperature"].isNull() ? 21.0f : e["targetTemperature"].as<float>();
          if (!HeatingFeedbackLogic::validTarget(target)) {
            if (mode == "heating_on") return;
            target = HeatingFeedbackLogic::validTarget(targetTemp) ? targetTemp : 21.0f;
          }

          int sH = e["startTimeHour"]   | 0;
          int sM = e["startTimeMinute"] | 0;
          int eH = e["endTimeHour"]     | -1;
          int eM = e["endTimeMinute"]   | -1;
          int eDOW = e["dayOfWeek"]     | 1;
          String specDate = e["specificDate"] | "";
          bool entryOptimum = e["optimumStart"] | false;
          bool applyOptimum = (entryOptimum || optStartEnabled) && mode == "heating_on" && outTemp <= 5;

          bool mToday = entryMatchesDay(repeat, eDOW, specDate, Y, M, D, dow, todayStr, e);
          bool mPrev  = entryMatchesDay(repeat, eDOW, specDate, pY, pM, pD, pDow, prevStr, e);
          bool mNext  = entryMatchesDay(repeat, eDOW, specDate, nY, nM, nD, nDow, nextStr, e);

          ScheduleLogic::Window w = ScheduleLogic::evaluateWindow(
              nowMin, sH, sM, eH, eM, applyOptimum, mToday, mPrev, mNext);

          String entryId = e["id"] | "";
          if (!entryId.length()) entryId = fallbackIdx;
          const char* occDate = w.usesPrevOccurrence ? prevStr : todayStr;

          if (w.activeNow) {
            anyActiveNow = true;
            String keyStart = String(occDate) + "/" + schedId + "/" + entryId + "/S/" +
                              String(w.startMin) + "/" + String(w.endMin) + "/" +
                              mode + "/" + String((int)roundf(target * 10.0f));
            if (!wasRecentlyFired(keyStart, nowMs)) {
              pendingStart.has = true;
              pendingStart.mode = mode;
              pendingStart.target = target;
              pendingStart.key = keyStart;
            }
          } else if (w.inEndGrace && mode == "heating_on") {
            String keyEnd = String(occDate) + "/" + schedId + "/" + entryId + "/E/" + String(w.endMin);
            if (!wasRecentlyFired(keyEnd, nowMs)) {
              pendingEnd.has = true;
              pendingEnd.mode = "heating_off";
              pendingEnd.target = target;
              pendingEnd.key = keyEnd;
            }
          }
        };

        for (JsonPair kv : doc.as<JsonObject>()) {
          String schedId = kv.key().c_str();
          JsonObject sched = kv.value().as<JsonObject>();
          bool schedEnabled = sched["isEnabled"].isNull() ? true : sched["isEnabled"].as<bool>();
          if (!schedEnabled) continue;

          JsonVariant entriesVar = sched["entries"];
          if (entriesVar.is<JsonArray>()) {
            JsonArray entries = entriesVar.as<JsonArray>();
            for (uint16_t i = 0; i < entries.size(); i++) {
              if (entries[i].is<JsonObject>()) {
                processEntry(schedId, String(i), entries[i].as<JsonObject>());
              }
            }
          } else if (entriesVar.is<JsonObject>()) {
            for (JsonPair ekv : entriesVar.as<JsonObject>()) {
              if (ekv.value().is<JsonObject>()) {
                processEntry(schedId, String(ekv.key().c_str()), ekv.value().as<JsonObject>());
              }
            }
          }
        }
      }
    }
  }

  if (!fetchOk) return;

  bool applyFailed = false;
  if (pendingEnd.has && !anyActiveNow) {
    if (fbApplySchedule(pendingEnd.mode, pendingEnd.target, epoch)) {
      markFired(pendingEnd.key, nowMs);
      Serial.printf("[SCHED] End applied: %s\n", pendingEnd.key.c_str());
    } else {
      applyFailed = true;
      Serial.printf("[SCHED] End apply failed, will retry: %s\n", pendingEnd.key.c_str());
    }
  }

  if (pendingStart.has) {
    if (fbApplySchedule(pendingStart.mode, pendingStart.target, epoch)) {
      markFired(pendingStart.key, nowMs);
      Serial.printf("[SCHED] Start applied: %s -> %s (%.1fC)\n",
                    pendingStart.key.c_str(), pendingStart.mode.c_str(), pendingStart.target);
    } else {
      applyFailed = true;
      Serial.printf("[SCHED] Start apply failed, will retry: %s\n", pendingStart.key.c_str());
    }
  }

  if (applyFailed) {
    lastSchedulePoll = nowMs - SCHEDULE_POLL_MS + SCHEDULE_RETRY_MS;
  }
}

uint32_t lastFbPush = 0;
uint32_t lastOwmPull = 0;
const uint32_t FB_PERIOD_MS  = 30000;
const uint32_t OWM_PERIOD_MS = 600000;

uint32_t lastLogPush = 0;
const uint32_t LOG_PERIOD_MS = 300000;

void wifiConnect() {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false); // Kablonet modemle uyku kaynaklı kopmaları önler
  WiFi.setAutoReconnect(true);
  wifiRetry.take(millis(), NETWORK_RETRY_MS);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

void wifiMaintain() {
  const uint32_t now = millis();
  const bool connected = WiFi.status() == WL_CONNECTED;
  if (connected) {
    if (!wifiWasConnected) {
      Serial.print("[WiFi] Connected, IP: ");
      Serial.println(WiFi.localIP());
      lastDevicePoll = now - DEVICE_POLL_MS;
      lastOwmPull = now - OWM_PERIOD_MS;
    }
    wifiRetry.reset();
  } else {
    if (wifiRetry.take(now, NETWORK_RETRY_MS)) {
      WiFi.reconnect();
    }
  }
  wifiWasConnected = connected;
  if (uint32_t(now - networkStatsMs) >= 30000) {
    networkStatsMs = now;
    Serial.printf("[NET] uptime=%lu s wifi=%d ip=%s heap=%u minHeap=%u\n",
      (unsigned long)(now / 1000), (int)WiFi.status(),
      connected ? WiFi.localIP().toString().c_str() : "0.0.0.0",
      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap());
  }
}

void setup() {
  Serial.begin(115200);
  initSslMutex();
  Serial.printf("[BOOT] resetReason=%d (%s)\n",
                (int)esp_reset_reason(), getResetReasonName(esp_reset_reason()));
  LoopWatchdog::reportBoot();

  Wire.begin(I2C_SDA, I2C_SCL);
  Wire.setClock(100000);

  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) {
    Serial.println("[OLED] Ekran bulunamadi, ekransiz devam ediliyor!");
  }
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  if (BUILTIN_LED_PIN >= 0) {
    pinMode(BUILTIN_LED_PIN, OUTPUT);
    digitalWrite(BUILTIN_LED_PIN, LED_ACTIVE_HIGH ? LOW : HIGH);
  }

  wifiConnect();
  wolUDP.begin(WOL_PORT);
  if (WiFi.status() == WL_CONNECTED) {
    firebaseLogin();
    pollWeatherAssistantConfig();
  }
  timeClient.begin();
  heatingBegin();
  WizBridge::begin();
  setupLocalWebServer();

  lastFbPush = millis() - FB_PERIOD_MS;
  lastDevicePoll = millis() - DEVICE_POLL_MS;

  if (!sht30.begin(0x44)) {
    sht30.begin(0x45);
  }

  if (WiFi.status() == WL_CONNECTED) {
    int tExt; enum Weather wExt;
    if (fetchOpenWeather(tExt, wExt)) { outTemp = tExt; weather = wExt; owmIconValid = true; }
  }

  LoopWatchdog::begin();
  ConnectivityRecovery::begin();
}

void loop() {
  wifiMaintain();
  server.handleClient();

  firebaseEnsureAuth();
  if (WiFi.status() == WL_CONNECTED) {
    timeClient.update();
    logBootResetToFirebase();
  }

  int hourNow = timeClient.getHours();
  bool quiet = isQuietHour(hourNow);
  oledPower(!quiet);

  char buf[6]; sprintf(buf, "%02d:%02d", timeClient.getHours(), timeClient.getMinutes());
  timeStr = String(buf);

  pollDeviceSnapshot();
  uint32_t now = millis();

  if (now - lastFbPush >= FB_PERIOD_MS) {
    float tC = sht30.readTemperature();
    float hP = sht30.readHumidity();
    if (HeatingFeedbackLogic::validSensor(tC,hP)) {
      heatingMeasured(tC,hP);
      inTempF = roundf(tC * 10.0f) / 10.0f;
      inTempI = (int)inTempF;
      inTempD = (int)roundf((inTempF - (float)inTempI) * 10.0f);
      inHum   = (int)roundf(hP);

      thermostatDecideAndPush(inTempF);

      if (WiFi.status() == WL_CONNECTED) {
        uint32_t epoch = timeClient.getEpochTime();
        fbUpdateTempHum(inTempF, inHum, epoch);
      }
    }
    lastFbPush = now;
  }

  // 5 dakikalık sensör logu: Başarısız olursa 5 dk beklemek yerine 15 sn sonra tekrar dener
  if (now - lastLogPush >= LOG_PERIOD_MS) {
    if (WiFi.status() == WL_CONNECTED && heatingSensorReady()) {
      uint32_t epoch = timeClient.getEpochTime();
      if (fbLogTempHum(inTempF, inHum, epoch)) {
        lastLogPush = now;
        Serial.println("[LOG] OK");
      } else {
        lastLogPush = now - LOG_PERIOD_MS + 15000;
        Serial.println("[LOG] FAIL - retry in 15s");
      }
    } else {
      lastLogPush = now - LOG_PERIOD_MS + 15000;
    }
  }

  pollWakeCommand();
  pollSchedulesAndApply();
  publishHeatingFeedback();
  WizBridge::tick();

  // 10 dakikalık OWM ve Hava Durumu Asistanı güncellemesi
  if (WiFi.status() == WL_CONNECTED && (now - lastOwmPull >= OWM_PERIOD_MS)) {
    if (ESP.getFreeHeap() > 42000) {
      int tExt; enum Weather wExt;
      if (fetchOpenWeather(tExt, wExt)) { outTemp = tExt; weather = wExt; owmIconValid = true; }
      pollWeatherAssistantConfig();
      lastOwmPull = now;
    } else {
      lastOwmPull = now - OWM_PERIOD_MS + 5000;
    }
  }

  if (!quiet) drawScreen();
  delay(300);
  ConnectivityRecovery::tick();
  LoopWatchdog::completedCycle();
}
