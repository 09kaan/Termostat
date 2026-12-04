#pragma once
#include <stdint.h>
namespace ConnectivityRecoveryLogic {
constexpr uint32_t kFastFailureMs = 5UL * 60UL * 1000UL;
constexpr uint32_t kSlowFailureMs = 30UL * 60UL * 1000UL;
constexpr uint32_t kFastRestartLimit = 3;
constexpr uint32_t kSlowRestartLimit = 5;
constexpr uint32_t kTotalRestartLimit = kFastRestartLimit + kSlowRestartLimit;
constexpr uint32_t kHealthyFreshMs = 60UL * 1000UL;
constexpr uint32_t kHealthyRearmMs = 5UL * 60UL * 1000UL;
inline bool elapsed(uint32_t now,uint32_t then,uint32_t duration){return uint32_t(now-then)>=duration;}
enum class Reason { None, WiFi, ControlRead, ControllerReport };
struct Decision {Reason reason;bool restart;bool sequenceRearmed;uint32_t waitMs;};
struct Policy {
 bool started=false,controlSeen=false,reportSeen=false,stable=false,restartIssued=false;
 uint32_t wifiAt=0,controlAt=0,reportAt=0,stableAt=0,used=0;
 void begin(uint32_t now,uint32_t retainedUsed){
  started=true;controlSeen=false;reportSeen=false;stable=false;restartIssued=false;
  wifiAt=controlAt=reportAt=now;stableAt=now;
  used=retainedUsed<=kTotalRestartLimit?retainedUsed:0;
 }
 uint32_t waitMs()const{return used>=kTotalRestartLimit?0:used<kFastRestartLimit?kFastFailureMs:kSlowFailureMs;}
 uint32_t fastUsed()const{return used<kFastRestartLimit?used:kFastRestartLimit;}
 uint32_t slowUsed()const{return used>kFastRestartLimit?used-kFastRestartLimit:0;}
 const char* phase()const{return used>=kTotalRestartLimit?"stopped":used<kFastRestartLimit?"fast":"slow";}
 // Projection ONLY for a report that will successfully reach Firebase now.
 // Does not mark an attempted PATCH as a real success or alter policy state.
 uint32_t remainingAfterReport(uint32_t now)const{
  const uint32_t wait=waitMs(), age=uint32_t(now-controlAt);
  return !started||!wait||restartIssued||age>=wait?0:wait-age;
 }
 void controlSuccess(uint32_t now){if(started){controlSeen=true;controlAt=now;}}
 void reportSuccess(uint32_t now){if(started){reportSeen=true;reportAt=now;}}
 Decision tick(uint32_t now,bool wifi){
  Decision d={Reason::None,false,false,waitMs()};if(!started)return d;
  if(wifi)wifiAt=now;
  const bool healthy=wifi&&controlSeen&&reportSeen&&
   !elapsed(now,controlAt,kHealthyFreshMs+1)&&!elapsed(now,reportAt,kHealthyFreshMs+1);
  if(healthy){
   if(!stable){stable=true;stableAt=now;}
   if(used&&elapsed(now,stableAt,kHealthyRearmMs)){used=0;d.sequenceRearmed=true;}
  }else stable=false;
  d.waitMs=waitMs();
  if(restartIssued||used>=kTotalRestartLimit)return d;
  if(elapsed(now,wifiAt,d.waitMs))d.reason=Reason::WiFi;
  else if(elapsed(now,controlAt,d.waitMs))d.reason=Reason::ControlRead;
  else if(elapsed(now,reportAt,d.waitMs))d.reason=Reason::ControllerReport;
  if(d.reason==Reason::None)return d;
  // Total budget: three fast plus five slow resets, then keep reconnecting without reset.
  ++used;
  restartIssued=true;d.restart=true;return d;
 }
};
}
