// Switching the modem on, step by step (docs/firmware.md, "Switching the modem on"). The step under way is written in
// RTC memory as it begins, so that after a reset the next boot knows where it stopped; and how long the rail had been
// off before it went up: the soft start was proven for a rail off ten minutes (docs/modem-soft-start.md), not for
// hours. Both go out with the reports (rail_rest_s, rst_step, rst_rest_s). Between two switch-ons, the rail's
// capacitors are topped up at every wake (power::railTopUp()): its pulses alone, the rail staying off.
#pragma once
#include <stdint.h>
#include <time.h>

#include "state.h"

namespace switchon {

enum Step : uint8_t {
  kOff = 0,      // rail off, nothing under way
  kTopUp,        // rail off, its capacitors topped up: the pulses alone
  kRail,         // the rail goes up: the pulses...
  kRailEdge,     // ...then up for good, and a short wait (the brown-outs seen so far happened in these two)
  kGps,          // rail up, the GPS searching, the modem off
  kModemStart,   // the modem being started: settling, PWRKEY, waiting for its first answer
  kModemOn,      // it answers: SIM, network, data, reports
  kModemOff,     // being switched off
};
constexpr uint8_t  kStepUnknown = 0xFF;     // resetStep: no abnormal reset since this firmware came
constexpr uint16_t kRestUnknown = 0xFFFF;   // the first switch-on, or a rest the clock cannot tell
constexpr uint16_t kRestMaxS = 0xFFFE;      // 18 h and more

inline const char* stepName(uint8_t s) {
  static const char* const kNames[] = {"off", "topup",       "rail",     "rail_edge",
                                       "gps", "modem_start", "modem_on", "modem_off"};
  return s < sizeof(kNames) / sizeof(kNames[0]) ? kNames[s] : "?";
}

// A time kept in 32 bits, 0 meaning "none".
inline uint32_t stamp(int64_t now) {
  return now < 1 ? 1u : (now > 0xFFFFFFFFLL ? 0xFFFFFFFFu : static_cast<uint32_t>(now));
}

inline void initState() {
  g_st.powerStep = kOff;
  g_st.resetStep = kStepUnknown;
  g_st.topUpPaused = 0;
  g_st.railOffAt = 0;
  g_st.railRestS = kRestUnknown;
  g_st.resetRestS = kRestUnknown;
}

// Past the rail's final step without a reset: a switch-on gets through, top-ups may run again.
inline void leave() {
  if (g_st.powerStep == kRailEdge) g_st.topUpPaused = 0;
}

// Before each step; kTopUp before the pulses of a top-up, kOff after them.
inline void step(Step s) {
  leave();
  g_st.powerStep = s;
}

// How long the rail has been off, at `now`.
inline uint16_t restS(int64_t now) {
  const uint32_t off = g_st.railOffAt;
  if (off == 0 || now < static_cast<int64_t>(off)) return kRestUnknown;
  const int64_t rest = now - static_cast<int64_t>(off);
  return rest > kRestMaxS ? kRestMaxS : static_cast<uint16_t>(rest);
}

// The rail goes up from off (power::modemRailOn(), gpsRailOn()), before the pulses: how long it rested.
inline void railUp() {
  g_st.railRestS = restS(static_cast<int64_t>(time(nullptr)));
  g_st.powerStep = kRail;
}

// After the pulses of a switch-on: up for good.
inline void railEdge() { g_st.powerStep = kRailEdge; }

// A reset that stopped this step came as the rail went up: its capacitors were being charged (policy::quickRetryAtBoot).
inline bool atSwitchOn(uint8_t s) { return s == kRail || s == kRailEdge; }

// The rail goes off (power::modemSafe(), the rail being up): nothing under way any more, and its rest starts. Without
// the time, the next rest is unknown: the deadline handler may not read it (setup() may have been stopped holding the
// clock's lock).
inline void railOff(bool timeKnown) {
  leave();
  g_st.railOffAt = timeKnown ? stamp(static_cast<int64_t>(time(nullptr))) : 0u;
  g_st.powerStep = kOff;
}

// At boot, once the reset is known and the time base checked: the step an abnormal reset stopped is kept for the
// reports, and a rail that was going up or up went off with the reset, its rest starting about now (a top-up leaves it
// off: its rest goes on). A top-up found under way was cut short, whatever the reset (a finished one ends in kOff): they
// pause, since pulses that brown the box out every minute would make a loop of resets.
inline void atBoot(bool abnormal, int64_t now) {
  if (abnormal) {
    g_st.resetStep = g_st.powerStep;
    g_st.resetRestS = g_st.powerStep == kOff ? kRestUnknown : (g_st.powerStep == kTopUp ? restS(now) : g_st.railRestS);
  }
  if (g_st.powerStep == kTopUp) g_st.topUpPaused = 1;
  if (g_st.powerStep != kOff) {
    if (g_st.powerStep != kTopUp) g_st.railOffAt = stamp(now);
    g_st.powerStep = kOff;
  }
}

}  // namespace switchon
