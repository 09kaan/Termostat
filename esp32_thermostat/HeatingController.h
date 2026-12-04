#pragma once
#include "HeatingFeedbackLogic.h"

static JsonDocument heatingControl;
static String heatingETag, heatingSession, heatingControlId, heatingDecisionId;
static uint32_t heatingCounter=0, heatingMeasurementMs=0, heatingControlMs=0, heatingPublishMs=0;
static int64_t heatingMeasurementAt=0;
static bool heatingHasMeasurement=false, heatingHasControl=false, heatingPublished=false;
static bool heatingLastDesired=false, heatingLastReady=false;
static String heatingLastControl;

static int64_t heatingNow(){return (int64_t)time(nullptr)*1000LL;}
static bool heatingClock(){return time(nullptr)>1704067200;}
static String heatingUnique(const char* prefix){return String(prefix)+"_"+String((uint32_t)esp_random(),HEX)+"_"+String(millis(),HEX)+"_"+String(++heatingCounter);}
static void heatingBegin(){heatingSession=heatingUnique("c32");configTime(0,0,"time.google.com","pool.ntp.org");}
static bool heatingSensorReady(){return heatingHasMeasurement&&heatingClock()&&HeatingFeedbackLogic::fresh(heatingNow(),heatingMeasurementAt,90000);}
static bool heatingControlReady(){return heatingHasControl&&!HeatingFeedbackLogic::elapsed(millis(),heatingControlMs,75000);}

static void heatingMeasured(float temperature,float humidity){
 if(!HeatingFeedbackLogic::validSensor(temperature,humidity)||!heatingClock())return;
 heatingHasMeasurement=true;heatingMeasurementMs=millis();heatingMeasurementAt=heatingNow();
}

static String heatingControlURL(){return String("https://")+FIREBASE_HOST+"/devices/device1/control.json?auth="+firebaseIdToken;}

static bool heatingGetControl(String& body){
 if(!firebaseEnsureAuth())return false;
 SslLockGuard lock;
 if(!lock.acquired()||ESP.getFreeHeap()<36000)return false;
 WiFiClientSecure client;client.setInsecure();client.setHandshakeTimeout(5);
 HTTPClient http;http.setTimeout(5000);http.setConnectTimeout(3000);
 if(!http.begin(client,heatingControlURL()))return false;
 const char* headers[]={"ETag"};http.collectHeaders(headers,1);http.addHeader("X-Firebase-ETag","true");
 int code=http.GET();if(code==200){body=http.getString();heatingETag=http.header("ETag");}
 http.end();return code==200&&heatingETag.length()>0;
}

static bool heatingLegacyValue(const char* name,String& body){
 String url=String("https://")+FIREBASE_HOST+"/devices/device1/"+name+".json?auth="+firebaseIdToken;
 return httpsGET(url,body);
}

// Kombi açıldığında veya kapandığında Analiz/Maliyet ekranı için Firebase'e log yazar
static void writeHeatingLog(bool activeOn, const char* sourceTag) {
 if (!firebaseEnsureAuth()) return;
 SslLockGuard lock;
 if (!lock.acquired() || ESP.getFreeHeap() < 36000) return;
 time_t epoch = time(nullptr);
 if (epoch < 1704067200) return;
 struct tm *tmx = gmtime(&epoch);
 char dateBuf[11], timeBuf[9];
 sprintf(dateBuf, "%04d-%02d-%02d", tmx->tm_year+1900, tmx->tm_mon+1, tmx->tm_mday);
 sprintf(timeBuf, "%02d:%02d:%02d", tmx->tm_hour, tmx->tm_min, tmx->tm_sec);

 String logUrl = String("https://") + FIREBASE_HOST + "/devices/device1/log.json?auth=" + firebaseIdToken;
 JsonDocument logDoc;
 logDoc["timestamp"] = String(dateBuf) + "T" + String(timeBuf) + "Z";
 logDoc["mode"] = activeOn ? "on" : "off";
 logDoc["isHeating"] = activeOn;
 logDoc["source"] = sourceTag;
 String logBody;
 serializeJson(logDoc, logBody);

 WiFiClientSecure client; client.setInsecure(); client.setHandshakeTimeout(5);
 HTTPClient http;
 if (http.begin(client, logUrl)) {
   http.addHeader("Content-Type", "application/json");
   http.POST(logBody);
   http.end();
 }
}

static bool heatingAdopt(JsonDocument& doc){
 String mode = doc["mode"] | "";
 if(mode=="heating_on") mode="on";
 if(mode=="heating_off") mode="off";
 if(doc["targetTemperature"].isNull()) return false;
 float target = (float)(doc["targetTemperature"] | 0.0f);
 if((mode!="on"&&mode!="off"&&mode!="manual")||!HeatingFeedbackLogic::validTarget(target))return false;
 String id = doc["id"] | "";
 if(!id.length()) id="bootstrap_"+heatingSession;
 if(id.length()>128) return false;

 if (heatingHasControl && deviceMode != mode) {
   writeHeatingLog(mode == "on", "mode_change");
 }

 deviceMode=mode;targetTemp=target;heatingControlId=id;heatingHasControl=true;heatingControlMs=millis();return true;
}

static bool heatingPutControl(JsonDocument& next){
 if(!heatingETag.length()||!firebaseEnsureAuth())return false;
 String body;serializeJson(next,body);
 int code = 0;
 String response = "";
 {
   SslLockGuard lock;
   if(!lock.acquired()||ESP.getFreeHeap()<36000)return false;
   WiFiClientSecure client;client.setInsecure();client.setHandshakeTimeout(5);
   HTTPClient http;http.setTimeout(5000);http.setConnectTimeout(3000);
   if(!http.begin(client,heatingControlURL()))return false;
   http.addHeader("Content-Type","application/json");http.addHeader("if-match",heatingETag);
   code=http.PUT(body);
   if(code==200) response=http.getString();
   http.end();
 }
 if(code!=200){if(code==412)heatingHasControl=false;return false;}
 heatingETag="";
 if(deserializeJson(heatingControl,response))return false;
 if(!heatingAdopt(heatingControl))return false;
 JsonDocument mirror;
 mirror["mode"]=deviceMode;
 mirror["targetTemperature"]=targetTemp;
 String wire;serializeJson(mirror,wire);
 httpsPATCH(String("https://")+FIREBASE_HOST+"/devices/device1.json?auth="+firebaseIdToken,wire);
 return true;
}

static void heatingProcessAutomation(){
 JsonVariant a = heatingControl["automation"];
 if(a.isNull() || (bool)(a["handled"] | false)) return;
 JsonDocument next;
 next.set(heatingControl);
 String mode = a["mode"] | "";
 String id = a["id"] | "";
 int64_t issued = (int64_t)(a["issuedAt"] | 0LL);
 int64_t requested = (int64_t)(a["requestedAt"] | 0LL);
 int ttl = (int)(a["ttlMs"] | 0);
 bool valid = heatingClock()&&id.length()>0&&id.length()<=128&&(mode=="on"||mode=="off")&&
  HeatingFeedbackLogic::automationFresh(heatingNow(),issued,requested,ttl);
 float target = !a["targetTemperature"].isNull() ? (float)(a["targetTemperature"] | targetTemp) : targetTemp;
 valid = valid && HeatingFeedbackLogic::validTarget(target);
 next["automation"]["handled"]=true;
 next["automation"]["result"]=deviceMode=="manual"?"skipped_manual":valid?"accepted":"expired_or_invalid";
 if(deviceMode!="manual"&&valid){
  next["id"]=id;next["mode"]=mode;next["targetTemperature"]=target;
  next["source"]=a["source"]|"automation";
  next["requestedAt"][".sv"]="timestamp";
 }
 heatingPutControl(next);
}

static bool heatingPollControl(){
 String body;if(!heatingGetControl(body))return false;
 if(deserializeJson(heatingControl,body)||heatingControl.overflowed())return false;
 if(heatingControl["mode"].isNull()){
  String raw;if(!heatingLegacyValue("mode",raw))return false;
  JsonDocument legacy;if(deserializeJson(legacy,raw)||legacy.isNull())return false;
  String m = legacy.as<String>();
  if(!m.length()) return false;
  heatingControl["mode"]=m;
 }
 if(heatingControl["targetTemperature"].isNull()){
  String raw;if(!heatingLegacyValue("targetTemperature",raw))return false;
  JsonDocument legacy;if(deserializeJson(legacy,raw)||legacy.isNull())return false;
  float t = (float)(legacy | 0.0f);
  if(!HeatingFeedbackLogic::validTarget(t)) return false;
  heatingControl["targetTemperature"]=t;
 }
 if(!heatingAdopt(heatingControl))return false;
 heatingProcessAutomation();ConnectivityRecovery::controlSuccess();return true;
}

static bool heatingApplySchedule(const String& given,float target){
 if(!heatingControlReady()||deviceMode=="manual"||!HeatingFeedbackLogic::validTarget(target))return false;
 String mode=given;if(mode=="heating_on")mode="on";if(mode=="heating_off")mode="off";
 if(mode!="on"&&mode!="off")return false;
 if(!heatingPollControl()||deviceMode=="manual"||!heatingETag.length())return false;
 JsonDocument next;
 next.set(heatingControl);
 next["id"]=heatingUnique("schedule");next["mode"]=mode;next["targetTemperature"]=target;next["source"]="schedule";
 next["requestedAt"][".sv"]="timestamp";
 return heatingPutControl(next);
}

static void publishHeatingFeedback(){
 if(WiFi.status()!=WL_CONNECTED||!firebaseEnsureAuth()||!heatingClock())return;
 bool sensor=heatingSensorReady(),ready=heatingControlReady();
 bool desired=HeatingFeedbackLogic::decide(deviceMode=="on",sensor&&ready,targetTemp,inTempF,isHeating);
 bool changed=!heatingPublished||desired!=heatingLastDesired||heatingControlId!=heatingLastControl||
  (sensor&&ready)!=heatingLastReady;
 if(changed){
  if (heatingPublished && desired != heatingLastDesired) {
    writeHeatingLog(desired, "relay_decision");
  }
  heatingDecisionId=heatingUnique("decision");heatingPublished=false;
  heatingLastDesired=desired;heatingLastControl=heatingControlId;heatingLastReady=sensor&&ready;
 }
 if(!changed&&heatingPublished&&!HeatingFeedbackLogic::elapsed(millis(),heatingPublishMs,15000))return;
 isHeating=desired;
 JsonDocument patch;
 JsonObject c = patch["feedback/controller"].to<JsonObject>();
 JsonObject recovery = c["recovery"].to<JsonObject>();
 recovery["protocol"]=1;
 recovery["phase"]=ConnectivityRecovery::policy.phase();
 recovery["fastUsed"]=ConnectivityRecovery::policy.fastUsed();
 recovery["slowUsed"]=ConnectivityRecovery::policy.slowUsed();
 recovery["fastLimit"]=ConnectivityRecoveryLogic::kFastRestartLimit;
 recovery["slowLimit"]=ConnectivityRecoveryLogic::kSlowRestartLimit;
 recovery["waitMs"]=ConnectivityRecovery::policy.waitMs();
 recovery["remainingMs"]=ConnectivityRecovery::policy.remainingAfterReport(millis());

 c["protocol"]=1;c["sessionId"]=heatingSession;c["lastSeen"][".sv"]="timestamp";
 c["controlId"]=heatingControlId;c["decisionId"]=heatingDecisionId;c["requestedOn"]=desired;
 c["sensorValid"]=sensor;c["controlReady"]=ready;c["measurementAt"]=heatingMeasurementAt;
 c["mode"]=deviceMode;c["targetTemperature"]=targetTemp;
 JsonObject r = patch["feedback/relayRequest"].to<JsonObject>();
 r["id"]=heatingDecisionId;r["controllerSession"]=heatingSession;r["controlId"]=heatingControlId;
 r["mode"]=deviceMode;r["on"]=desired;
 patch["isHeating"]=desired;
 if(patch.overflowed())return;
 String wire;serializeJson(patch,wire);
 bool ok=httpsPATCH(String("https://")+FIREBASE_HOST+"/devices/device1.json?auth="+firebaseIdToken,wire);
 if(ok){heatingPublished=true;heatingPublishMs=millis();ConnectivityRecovery::reportSuccess();}
}
