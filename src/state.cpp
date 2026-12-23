#include "state.h"

#include <Arduino.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "policy.h"
#include "switch_on.h"
#include "trace_store.h"

// Change the low byte whenever the meaning changes, and when fields are added: new ones can fit in
// padding and leave the size unchanged.
static constexpr uint32_t kMagic = 0xE2008008u;
static constexpr uint32_t kMagicBefore = 0xE2008007u;   // same layout, without the fields set below

static_assert(sizeof(PersistState) == 224 && offsetof(PersistState, lastWakeAt) == 16 &&
                  offsetof(PersistState, socAt) == 40 && offsetof(PersistState, live) == 48 &&
                  offsetof(PersistState, cabinKnown) == 56 && offsetof(PersistState, lat) == 80 &&
                  offsetof(PersistState, lastAtHome) == 128 && offsetof(PersistState, cellFailStreak) == 129 &&
                  offsetof(PersistState, lastCellAttemptAt) == 136 && offsetof(PersistState, publishCount) == 180 &&
                  offsetof(PersistState, wifiMqttFails) == 220,
              "the layout must not move: the state and the clock are kept over an update");
static_assert(offsetof(PersistState, powerStep) == 25 && offsetof(PersistState, cellAttempt) == 26 &&
                  offsetof(PersistState, quickRetry) == 27 && offsetof(PersistState, quickRetries) == 50 &&
                  offsetof(PersistState, resetStep) == 57 && offsetof(PersistState, topUpPaused) == 58 &&
                  offsetof(PersistState, railOffAt) == 76 &&
                  offsetof(PersistState, railRestS) == 132 && offsetof(PersistState, resetRestS) == 134 &&
                  offsetof(PersistState, quickRetriesFailed) == 158,
              "the switch-on fields live in what was padding: nothing else may move");

RTC_NOINIT_ATTR PersistState g_st;

void stateLoadOrInit() {
  if (g_st.magic == kMagic && g_st.size == sizeof(PersistState)) return;
  if (g_st.magic == kMagicBefore && g_st.size == sizeof(PersistState)) {   // just updated: the rest is good
    switchon::initState();
    g_st.cellAttempt = policy::kAttemptNone;
    g_st.quickRetry = 0;
    g_st.quickRetries = 0;
    g_st.quickRetriesFailed = 0;
    g_st.magic = kMagic;
    return;
  }
  memset(&g_st, 0, sizeof(g_st));
  g_st.magic = kMagic;
  g_st.size = sizeof(PersistState);
  g_st.packV = NAN;
  g_st.cabinC = NAN;
  g_st.lastAtHome = true;    // until a fix (or a Wi-Fi scan) says otherwise
  g_st.batFilling = true;    // a fresh start fills up to the ceiling once (chargeOn: false, as earlyBoot)
  switchon::initState();
}

void stateShiftTimestamps(int64_t deltaS) {
  if (deltaS == 0) return;
  int64_t* const stamps[] = {&g_st.lastWakeAt,     &g_st.socAt,
                             &g_st.cabinAt,        &g_st.fixAt,          &g_st.lastPublishAt,
                             &g_st.lastCellAttemptAt, &g_st.lastClockSyncAt, &g_st.lastClockAttemptAt};
  for (int64_t* t : stamps) *t += deltaS;
  for (uint32_t* t : {&g_st.rescueAt, &g_st.chargeSince, &g_st.liveCrashAt, &g_st.railOffAt}) {   // 0 = none
    if (*t == 0) continue;
    const int64_t v = static_cast<int64_t>(*t) + deltaS;
    *t = v < 1 ? 1u : static_cast<uint32_t>(v);
  }
  traceStoreShift(deltaS);   // the GPS trace waiting for the next report
}
