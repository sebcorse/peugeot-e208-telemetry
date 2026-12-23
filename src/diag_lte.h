// Diagnostic build (DIAG_LTE, env t-a7670g-diag): 4G trials on the 18650 alone with breadcrumbs. The
// records and the schedule are in lib/telemetry_core/diag_core.h; this side drives the board and keeps
// the ring in RTC slow memory (outside the linker's sections: the production firmware's layout is kept).
// Without DIAG_LTE every hook is an empty inline: the production build does not change.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "diag_core.h"

namespace diag {

#if DIAG_LTE

void boot(int resetReason);              // first thing after earlyBoot: closes a trial a reset cut short
// Decides whether this wake runs a trial (car not supplying us, battery high enough, trials left, this
// version already confirmed) and opens its record. vbat: the 18650 just read.
bool trialNow(bool batteryOnly, uint16_t vbatMv);
bool inTrial();
void endTrial(bool published);           // after netcell::down(): closes the record (ok or failed)
// Deep sleep after this wake: the schedule's while trials go on (battery only, at least DIAG_MIN_MV),
// else productionS.
uint32_t sleepS(bool batteryOnly, uint16_t vbatMv, uint32_t productionS);
// Appends ,"dg":{...} before the closing brace of a JSON object if it fits (the records otherwise go
// with the next report).
void appendJson(char* json, size_t cap);

// Hooks
void step(diagcore::Step s);             // breadcrumb, written before the step
void railOn();                           // net_cell: instrumented switch-on (variant, threshold, sampling)
void gpsRailOn();                        // main: the GPS window's switch-on, instrumented for variant kAway
bool forceGps();                         // main: this trial runs the GPS window, at home too (variant kAway)
void noteGps(bool fix, uint32_t waitedMs);
void railState(bool on, bool timeKnown = true);   // power.cpp: rail driven on or off (dates the off time)
void vbusGone();                         // main: the buck held through the sleep, cut at wake
void noteCbc(uint16_t mv);
void noteSession(int csq, uint32_t ms);
void noteHttp(int code);

#else

inline void boot(int) {}
inline bool trialNow(bool, uint16_t) { return false; }
inline bool inTrial() { return false; }
inline void endTrial(bool) {}
inline uint32_t sleepS(bool, uint16_t, uint32_t productionS) { return productionS; }
inline void appendJson(char*, size_t) {}
inline void step(diagcore::Step) {}
inline bool forceGps() { return false; }
inline void noteGps(bool, uint32_t) {}
inline void railState(bool, bool = true) {}
inline void vbusGone() {}
inline void noteCbc(uint16_t) {}
inline void noteSession(int, uint32_t) {}
inline void noteHttp(int) {}

#endif

}  // namespace diag
