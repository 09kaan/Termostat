#pragma once
#include <stdint.h>
#include <math.h>
namespace HeatingFeedbackLogic {
constexpr uint32_t kLinkMaxAgeMs=75000, kSensorMaxAgeMs=90000;
inline bool elapsed(uint32_t now,uint32_t then,uint32_t duration){return uint32_t(now-then)>=duration;}
inline bool fresh(int64_t now,int64_t stamp,int64_t maxAge){return stamp>=1704067200000LL&&stamp<=now+5000&&now-stamp<=maxAge;}
inline bool validTarget(float t){return isfinite(t)&&t>=10.0f&&t<=30.0f;}
inline bool validSensor(float t,float h){return isfinite(t)&&isfinite(h)&&t>=-20&&t<=60&&h>=0&&h<=100;}
inline bool decide(bool modeOn,bool sensorReady,float target,float current,bool wasOn){
 if(!modeOn||!sensorReady||!validTarget(target)||!isfinite(current))return false;
 if(wasOn&&current>=target)return false;
 if(!wasOn&&current<=target-0.5f)return true;
 return wasOn;
}
inline bool automationFresh(int64_t now,int64_t issued,int64_t requested,int ttl){
 return ttl==60000&&fresh(now,issued,ttl)&&fresh(now,requested,ttl);
}
inline bool relayRequestSafe(int64_t now,int64_t heartbeat,int64_t measurement,
 bool sensorValid,bool controlReady,bool identitiesMatch,bool modeOn,bool requestedOn){
 return fresh(now,heartbeat,kLinkMaxAgeMs)&&fresh(now,measurement,kSensorMaxAgeMs)&&
  sensorValid&&controlReady&&identitiesMatch&&(modeOn||!requestedOn);
}
}
