#pragma once
#include <stdint.h>

namespace ScheduleLogic {

struct Window {
  bool activeNow;
  bool inEndGrace;
  bool usesPrevOccurrence;
  int startMin;
  int endMin;
};

// Evaluates a schedule window at nowMin (0..1439).
// Supports same-day (e.g. 08:00-10:00), overnight (e.g. 22:00-06:00),
// and optimum-start shifting across midnight (e.g. 00:10 - 25m -> 23:45 prev day).
inline Window evaluateWindow(
    int nowMin,
    int rawStartH,
    int rawStartM,
    int rawEndH,
    int rawEndM,
    bool applyOptimumStart,
    bool matchToday,
    bool matchYesterday,
    bool matchTomorrow,
    int endGraceMinutes = 15) {
  Window w{false, false, false, 0, -1};
  int startMin = rawStartH * 60 + rawStartM;
  int endMin = (rawEndH >= 0 && rawEndM >= 0) ? (rawEndH * 60 + rawEndM) : -1;

  bool shiftedAcrossMidnight = false;
  if (applyOptimumStart) {
    startMin -= 25;
    if (startMin < 0) {
      startMin += 1440;
      shiftedAcrossMidnight = true;
    }
  }
  w.startMin = startMin;
  w.endMin = endMin;

  if (endMin < 0 || endMin == startMin) {
    // Point-in-time schedule without distinct end time
    if (shiftedAcrossMidnight) {
      if (matchTomorrow && nowMin == startMin) {
        w.activeNow = true;
      }
    } else if (matchToday && nowMin == startMin) {
      w.activeNow = true;
    }
    return w;
  }

  const bool overnight = shiftedAcrossMidnight || (endMin < startMin);
  if (!overnight) {
    // Same-day [startMin, endMin)
    if (matchToday) {
      if (nowMin >= startMin && nowMin < endMin) {
        w.activeNow = true;
        w.usesPrevOccurrence = false;
        return w;
      }
      if (nowMin >= endMin && nowMin < endMin + endGraceMinutes) {
        w.inEndGrace = true;
        w.usesPrevOccurrence = false;
        return w;
      }
    }
    // If endMin was close to midnight (e.g. 23:55), catch remaining grace minutes after 00:00
    if (matchYesterday && endMin + endGraceMinutes > 1440 &&
        nowMin < (endMin + endGraceMinutes - 1440)) {
      w.inEndGrace = true;
      w.usesPrevOccurrence = true;
    }
    return w;
  }

  // Overnight window [startMin (evening), endMin (next morning))
  // Nominal day is either the start day (normal overnight) or the end day (shiftedAcrossMidnight).
  const bool eveningMatches = shiftedAcrossMidnight ? matchTomorrow : matchToday;
  const bool morningMatches = shiftedAcrossMidnight ? matchToday : matchYesterday;

  if (eveningMatches && nowMin >= startMin) {
    w.activeNow = true;
    w.usesPrevOccurrence = false;
    return w;
  }
  if (morningMatches) {
    if (nowMin < endMin) {
      w.activeNow = true;
      w.usesPrevOccurrence = true;
      return w;
    }
    if (nowMin >= endMin && nowMin < endMin + endGraceMinutes) {
      w.inEndGrace = true;
      w.usesPrevOccurrence = true;
      return w;
    }
  }
  return w;
}

}  // namespace ScheduleLogic
