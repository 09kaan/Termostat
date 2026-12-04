#include <ESP8266WiFi.h>
#include <WiFiManager.h>
#include <FirebaseESP8266.h>
#include <ArduinoJson.h>
#include <ArduinoOTA.h>
#include <Ticker.h>
#include <time.h>
#include "RelayPolarity.h"
#include "HeatingFeedbackLogic.h"
#include "Esp8266Secrets.h"

#define FIREBASE_DATABASE_URL "https://termometer-4b9d6-default-rtdb.europe-west1.firebasedatabase.app/"

static const uint8_t RELAY_PIN=0;
static const char* FEEDBACK_PATH="/devices/device1/feedback";
static const char* OTA_HOSTNAME="termostat-esp8266";
FirebaseData fbdo;
FirebaseAuth auth;
FirebaseConfig config;
Ticker leaseWatchdog;
DynamicJsonDocument snapshot(6144);
bool haveSnapshot=false,ackDirty=true;
String relaySession,controllerSession,controlId,decisionId,reason="boot";
String appliedKey;
int64_t appliedAt=0;
uint32_t lastPoll=0,lastReport=0,lastErrorPrint=0;
volatile bool outputOn=false,leaseActive=false,watchdogTripped=false;
volatile uint32_t leaseUntil=0;

int offLevel(){return RELAY_ACTIVE_HIGH?LOW:HIGH;}
int onLevel(){return RELAY_ACTIVE_HIGH?HIGH:LOW;}
int64_t utcMs(){time_t t=time(nullptr);return t>=1704067200?int64_t(t)*1000:0;}
void forceOff(){
 leaseActive=false;digitalWrite(RELAY_PIN,offLevel());
 if(outputOn){outputOn=false;ackDirty=true;}
}
void pollLease(){
 if(leaseActive&&int32_t(millis()-leaseUntil)>=0){
  digitalWrite(RELAY_PIN,offLevel());outputOn=false;leaseActive=false;watchdogTripped=true;
 }
}
bool nonempty(JsonVariantConst v){return v.is<const char*>()&&strlen(v.as<const char*>())>0&&strlen(v.as<const char*>())<=192;}
void evaluate(){
 if(watchdogTripped){watchdogTripped=false;ackDirty=true;appliedKey="";}
 JsonObjectConst c=snapshot["controller"].as<JsonObjectConst>();
 JsonObjectConst q=snapshot["relayRequest"].as<JsonObjectConst>();
 const String mode=c["mode"]|"";
 bool identities=haveSnapshot&&c["protocol"]==1&&nonempty(c["sessionId"])&&nonempty(c["controlId"])&&nonempty(c["decisionId"])&&
  q["id"].is<const char*>()&&q["controllerSession"].is<const char*>()&&q["controlId"].is<const char*>()&&
  String(q["id"].as<const char*>())==String(c["decisionId"].as<const char*>())&&
  String(q["controllerSession"].as<const char*>())==String(c["sessionId"].as<const char*>())&&
  String(q["controlId"].as<const char*>())==String(c["controlId"].as<const char*>())&&
  (mode=="on"||mode=="off"||mode=="manual")&&String(q["mode"]|"")==mode&&
  q["on"].is<bool>()&&c["requestedOn"].is<bool>()&&q["on"].as<bool>()==c["requestedOn"].as<bool>();
 const int64_t now=utcMs(),seen=c["lastSeen"]|int64_t(0),measured=c["measurementAt"]|int64_t(0);
 const bool desired=q["on"]|false;
 const bool safe=HeatingFeedbackLogic::relayRequestSafe(now,seen,measured,c["sensorValid"]==true,c["controlReady"]==true,identities,mode=="on",desired);
 String nextReason;
 if(!haveSnapshot)nextReason="no_request";
 else if(!identities)nextReason="invalid_request";
 else if(!HeatingFeedbackLogic::fresh(now,seen,75000))nextReason="controller_stale";
 else if(c["sensorValid"]!=true||!HeatingFeedbackLogic::fresh(now,measured,90000))nextReason="sensor_stale";
 else if(c["controlReady"]!=true)nextReason="control_stale";
 else if(!safe)nextReason="invalid_request";
 else nextReason="applied";
 const String cs=c["sessionId"]|"",ci=c["controlId"]|"",di=c["decisionId"]|"";
 if(cs!=controllerSession||ci!=controlId||di!=decisionId||reason!=nextReason)ackDirty=true;
 controllerSession=cs;controlId=ci;decisionId=di;reason=nextReason;
 if(!safe){forceOff();appliedKey="";appliedAt=0;return;}
 const String key=cs+"/"+ci+"/"+di;
 if(key!=appliedKey||outputOn!=desired){
  leaseActive=false;digitalWrite(RELAY_PIN,desired?onLevel():offLevel());outputOn=desired;
  appliedAt=now;appliedKey=key;ackDirty=true;
  Serial.printf("[RÖLE] %s\n",outputOn?"ON":"OFF");
 }
 if(desired){
  const int64_t remaining=min(seen+75000-now,measured+90000-now);
  leaseUntil=millis()+uint32_t(remaining>0?remaining:0);leaseActive=true;
 }else leaseActive=false;
}
void printFirebaseError(const char* operation){
 if(HeatingFeedbackLogic::elapsed(millis(),lastErrorPrint,5000)){
  lastErrorPrint=millis();Serial.printf("[FIREBASE] %s: %s\n",operation,fbdo.errorReason().c_str());
 }
}
void readSnapshot(){
 if(!Firebase.getJSON(fbdo,FEEDBACK_PATH)){printFirebaseError("okuma");return;}
 String payload;fbdo.jsonObject().toString(payload,false);
 if(deserializeJson(snapshot,payload)){haveSnapshot=false;snapshot.clear();reason="invalid_json";ackDirty=true;return;}
 haveSnapshot=true;
}
void report(){
 FirebaseJson j;
 j.set("protocol",1);j.set("sessionId",relaySession);j.set("lastSeen/.sv","timestamp");
 j.set("controllerSession",controllerSession);j.set("controlId",controlId);j.set("decisionId",decisionId);
 j.set("outputOn",bool(outputOn));j.set("appliedAt",double(appliedAt));j.set("reason",reason);
 if(Firebase.setJSON(fbdo,String(FEEDBACK_PATH)+"/relay",j)){ackDirty=false;lastReport=millis();}
 else printFirebaseError("rapor");
}
void setup(){
 digitalWrite(RELAY_PIN,offLevel());pinMode(RELAY_PIN,OUTPUT);digitalWrite(RELAY_PIN,offLevel());
 Serial.begin(115200);Serial.println("\n[V10] ESP8266 başlıyor; röle güvenli OFF.");
 leaseWatchdog.attach_ms(250,pollLease);
 WiFi.mode(WIFI_STA);WiFi.setAutoReconnect(true);
 WiFiManager wm;wm.setConfigPortalTimeout(180);wm.autoConnect("KombiAyar");
 Serial.print("[WiFi] IP: ");Serial.println(WiFi.localIP());
 configTime(0,0,"pool.ntp.org","time.google.com");
 relaySession=String(ESP.getChipId(),HEX)+"-"+String(ESP.getCycleCount(),HEX)+"-"+String(micros(),HEX);
 config.api_key=FIREBASE_API_KEY;config.database_url=FIREBASE_DATABASE_URL;
 auth.user.email=FIREBASE_USER_EMAIL;auth.user.password=FIREBASE_USER_PASSWORD;
 config.timeout.socketConnection=5000;config.timeout.serverResponse=5000;
 Firebase.begin(&config,&auth);Firebase.reconnectWiFi(true);
 fbdo.setResponseSize(8192);fbdo.setBSSLBufferSize(4096,1024);
 ArduinoOTA.setHostname(OTA_HOSTNAME);ArduinoOTA.setPassword(OTA_PASSWORD);
 ArduinoOTA.onStart([](){forceOff();Serial.println("[OTA] Başladı; röle OFF.");});
 ArduinoOTA.onEnd([](){Serial.println("\n[OTA] Tamamlandı.");});
 ArduinoOTA.onProgress([](unsigned int p,unsigned int t){Serial.printf("[OTA] %u%%\r",p/(t/100));});
 ArduinoOTA.onError([](ota_error_t e){Serial.printf("[OTA] Hata[%u]\n",e);});
 ArduinoOTA.begin();Serial.printf("[OTA] Hazır: %s.local\n",OTA_HOSTNAME);
 lastPoll=millis()-3000;lastReport=millis()-10000;
}
void loop(){
 if(WiFi.status()==WL_CONNECTED)ArduinoOTA.handle();
 evaluate();
 if(WiFi.status()==WL_CONNECTED&&Firebase.ready()&&HeatingFeedbackLogic::elapsed(millis(),lastPoll,3000)){
  lastPoll=millis();readSnapshot();evaluate();
 }
 if(WiFi.status()==WL_CONNECTED&&Firebase.ready()&&(ackDirty||HeatingFeedbackLogic::elapsed(millis(),lastReport,10000))){
  static uint32_t lastAttempt=0;
  if(HeatingFeedbackLogic::elapsed(millis(),lastAttempt,3000)){lastAttempt=millis();evaluate();report();evaluate();}
 }
 static uint32_t lastAuthNotice=0;
 if(WiFi.status()==WL_CONNECTED&&!Firebase.ready()&&HeatingFeedbackLogic::elapsed(millis(),lastAuthNotice,5000)){
  lastAuthNotice=millis();Serial.println("[AUTH] Firebase oturumu bekleniyor.");
 }
 delay(20);
}
