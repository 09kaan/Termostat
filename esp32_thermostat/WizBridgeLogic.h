#pragma once
#include <stdint.h>
namespace WizBridgeLogic {
// Unsigned elapsed times are safe across the millis() wraparound.
inline bool elapsed(uint32_t now, uint32_t start, uint32_t duration) {
  return uint32_t(now - start) >= duration;
}
inline bool validTimes(int64_t now, int64_t issued, int64_t requested, int ttl) {
  return ttl > 0 && ttl <= 60000 && issued > 0 && requested > 0 &&
      issued <= now + 5000 && requested <= now + 5000 &&
      now - issued <= ttl && now - requested <= ttl;
}
struct Attempts {
  bool command = false;
  bool active = false;
  bool acknowledged = false;
  uint32_t start = 0, lastSet = 0, lastGet = 0;
  uint8_t sets = 0, gets = 0;
  void begin(bool isCommand, uint32_t now) {
    command = isCommand; active = true; acknowledged = false;
    start = now; lastSet = now; lastGet = now; sets = 0; gets = 0;
  }
  bool expired(uint32_t now) const {
    return active && elapsed(now, start, command ? 1300 : 600);
  }
  bool sendSet(uint32_t now) const {
    return active && command && !acknowledged && !expired(now) &&
        sets < 2 && (sets == 0 || elapsed(now, lastSet, 350));
  }
  bool sendGet(uint32_t now) const {
    if (!active || expired(now)) return false;
    if (command) return elapsed(now, start, 120) && gets < 5 &&
        (gets == 0 || elapsed(now, lastGet, 230));
    return gets < 2 && (gets == 0 || elapsed(now, lastGet, 220));
  }
  void didSet(uint32_t now) { ++sets; lastSet = now; }
  void didGet(uint32_t now) { ++gets; lastGet = now; }
  void stop() { active = false; }
};
inline uint32_t backoff(uint8_t failures) {
  if (failures == 0) return 0;
  return failures >= 6 ? 30000U : uint32_t(1000U << (failures - 1));
}
} // namespace WizBridgeLogic
