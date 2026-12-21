#include "state.h"

#include <Arduino.h>
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "trace_store.h"

// Change the low byte whenever the meaning changes, and when fields are added: new ones can fit in
// padding and leave the size unchanged.
static constexpr uint32_t kMagic = 0xE2008006u;
static constexpr uint32_t kMagicBefore = 0xE2008005u;   // same layout, without the fields set below

static_assert(sizeof(PersistState) == 224 && offsetof(PersistState, lastWakeAt) == 16 &&
                  offsetof(PersistState, socAt) == 40 && offsetof(PersistState, lat) == 80 &&
                  offsetof(PersistState, lastAtHome) == 128 && offsetof(PersistState, cellFailStreak) == 129 &&
                  offsetof(PersistState, lastCellAttemptAt) == 136 && offsetof(PersistState, publishCount) == 180 &&
                  offsetof(PersistState, wifiMqttFails) == 220,
              "the layout must not move: the state and the clock are kept over an update");

RTC_NOINIT_ATTR PersistState g_st;

void stateLoadOrInit() {
  if (g_st.magic == kMagic && g_st.size == sizeof(PersistState)) return;
  if (g_st.magic == kMagicBefore && g_st.size == sizeof(PersistState)) {   // just updated: the rest is good
    g_st.rescueAt = 0;
    g_st.chargeSince = 0;
    g_st.rescueLowWakes = 0;
    g_st.rescueCount = 0;
    g_st.rescueOn = false;
    g_st.idleReports = 0;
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
}

void stateShiftTimestamps(int64_t deltaS) {
  if (deltaS == 0) return;
  int64_t* const stamps[] = {&g_st.lastWakeAt,     &g_st.socAt,
                             &g_st.cabinAt,        &g_st.fixAt,          &g_st.lastPublishAt,
                             &g_st.lastCellAttemptAt, &g_st.lastClockSyncAt, &g_st.lastClockAttemptAt};
  for (int64_t* t : stamps) *t += deltaS;
  for (uint32_t* t : {&g_st.rescueAt, &g_st.chargeSince}) {   // 0 = none, else kept above 0
    if (*t == 0) continue;
    const int64_t v = static_cast<int64_t>(*t) + deltaS;
    *t = v < 1 ? 1u : static_cast<uint32_t>(v);
  }
  traceStoreShift(deltaS);   // the GPS trace waiting for the next report
}
