#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <esp_attr.h>
#include <esp_system.h>
#include "ConnectivityRecoveryLogic.h"
namespace ConnectivityRecovery {
using ConnectivityRecoveryLogic::Reason;
struct RetainedBudget {uint32_t magic;uint32_t used;uint32_t inverse;};
// Retain the total network-restart count through software resets; not flash storage.
// Power loss/brownout clears the sequence. RTC retention needs hardware testing.
RTC_NOINIT_ATTR static volatile RetainedBudget retained;
// New policy version: old saturated counter cannot represent the slow attempts.
// Exhaustion only suppresses network resets; the independent loop watchdog stays armed.
static const uint32_t kMagic=0x43524E34UL;
static ConnectivityRecoveryLogic::Policy policy;
static void saveBudget(uint32_t used){
 retained.magic=0;retained.used=used;retained.inverse=~used;retained.magic=kMagic;
}
static uint32_t loadBudget(){
 const esp_reset_reason_t reason=esp_reset_reason();
 if(reason==ESP_RST_POWERON||reason==ESP_RST_BROWNOUT||retained.magic!=kMagic||
  retained.used>ConnectivityRecoveryLogic::kTotalRestartLimit||retained.inverse!=~retained.used){saveBudget(0);}
 return retained.used;
}
static const char* reasonName(Reason reason){
 switch(reason){
  case Reason::WiFi:return "wifi_no_connection";
  case Reason::ControlRead:return "firebase_control_read_stale";
  case Reason::ControllerReport:return "firebase_controller_report_stale";
  default:return "none";
 }
}
static void begin(){
 policy.begin(millis(),loadBudget());
 Serial.printf("[RECOVERY] Armed: fast=300s x3, slow=1800s x5, healthy-rearm=300s, total-resets=%lu, next-wait=%lu s\n",
  (unsigned long)policy.used,(unsigned long)(policy.waitMs()/1000));
}
// Real canonical control GET + parse/adoption, not merely auth or WiFi state.
static void controlSuccess(){policy.controlSuccess(millis());}
// Real successful controller-feedback PATCH, not another endpoint's traffic.
static void reportSuccess(){policy.reportSuccess(millis());}
static void tick(){
 const bool wifi=WiFi.status()==WL_CONNECTED;
 const ConnectivityRecoveryLogic::Decision d=policy.tick(millis(),wifi);
 if(d.sequenceRearmed){saveBudget(0);Serial.println("[RECOVERY] Healthy for 5 min; 3+5 restart sequence rearmed");}
 if(!d.restart)return;
 saveBudget(policy.used);
 Serial.printf("[RECOVERY] Restart: %s, phase=%s, wait=%lu s, total-resets=%lu/8, wifi=%d\n",
  reasonName(d.reason),d.waitMs==ConnectivityRecoveryLogic::kFastFailureMs?"fast":"slow",
  (unsigned long)(d.waitMs/1000),(unsigned long)policy.used,(int)wifi);
 delay(50);
 ESP.restart();
}
}
