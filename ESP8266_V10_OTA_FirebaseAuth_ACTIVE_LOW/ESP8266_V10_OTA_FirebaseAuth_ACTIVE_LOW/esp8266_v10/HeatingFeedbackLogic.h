#pragma once
#include <stdint.h>
namespace HeatingFeedbackLogic {
constexpr uint32_t kLinkMaxAgeMs=75000, kSensorMaxAgeMs=90000;
inline bool elapsed(uint32_t now,uint32_t then,uint32_t duration){return uint32_t(now-then)>=duration;}
inline bool fresh(int64_t now,int64_t stamp,int64_t maxAge){return stamp>=1704067200000LL&&stamp<=now+5000&&now-stamp<=maxAge;}
inline bool relayRequestSafe(int64_t now,int64_t heartbeat,int64_t measurement,bool sensorValid,bool controlReady,bool identitiesMatch,bool modeOn,bool requestedOn){
 return fresh(now,heartbeat,kLinkMaxAgeMs)&&fresh(now,measurement,kSensorMaxAgeMs)&&sensorValid&&controlReady&&identitiesMatch&&(modeOn||!requestedOn);
}
}
