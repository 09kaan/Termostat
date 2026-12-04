#pragma once
#include <stdint.h>
namespace NetworkRecoveryLogic {
// All intervals must remain below 2^31 ms. Safe across millis() wrap.
struct RetryGate {
  bool attempted = false;
  uint32_t lastAttempt = 0;
  bool take(uint32_t now, uint32_t interval) {
    if (attempted && uint32_t(now - lastAttempt) < interval) return false;
    attempted = true; lastAttempt = now; return true;
  }
  void reset() { attempted = false; }
};
}
