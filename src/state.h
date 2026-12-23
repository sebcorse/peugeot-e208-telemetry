// State kept in RTC slow memory, NOT re-initialised by the bootloader (RTC_NOINIT_ATTR): it survives
// deep sleep, and also a panic, watchdog, brown-out or software reset, so a crash loop still sees its
// back-off. After a power loss its content is garbage: magic + size then no longer match and it
// restarts clean.
#pragma once
#include <stdint.h>

// The layout must not move from one version to the next (checked in state.cpp): an update then keeps this memory,
// and ESP-IDF's own RTC variables, the clock among them, stay where they were. New fields go into padding.
struct PersistState {
  uint32_t magic;
  uint32_t size;               // sizeof(PersistState): a layout change also forces a clean restart
  uint32_t bootCount;
  uint32_t rescueAt;           // time() of the last rescue charge start, 0 = none (policy::Rescue)
  int64_t  lastWakeAt;         // time() at the previous wake: detects a clock that went backwards
  // Last valid 0x5C3 reading
  bool     socKnown;
  // Switching the modem on (src/switch_on.h): where it stands, written before each step
  uint8_t  powerStep;          // switchon::Step
  uint8_t  cellAttempt;        // policy::Attempt: the 4G attempt under way, kAttemptNone between attempts
  uint8_t  quickRetry;         // armed at the boot after a brown-out that cut an attempt: the next wake tries again
  float    socPct;
  float    packV;              // NAN if the voltage field was not plausible
  uint32_t chargeSince;        // time() when the buck went on, 0 = off
  int64_t  socAt;              // time() of the reading
  // Live (policy::keepLive)
  bool     live;               // 4G kept up between two cycles. Found set at boot: that mode ended badly
  uint8_t  liveCrashes;
  uint16_t quickRetries;       // reports tried again a minute after a brown-out (saturates)
  uint32_t liveCrashAt;        // time() of the last one, 0 = none
  // Last cabin temperature
  bool     cabinKnown;
  uint8_t  resetStep;          // switchon::Step at the last abnormal reset (switchon::kStepUnknown)
  uint8_t  topUpPaused;        // a top-up browned the box out: none until a switch-on gets through
  float    cabinC;
  int64_t  cabinAt;
  // Last GPS fix
  bool     fixKnown;
  uint8_t  rescueLowWakes;
  uint16_t rescueCount;
  uint32_t railOffAt;          // time() when the modem rail last went off, 0 = unknown
  double   lat;
  double   lon;
  float    speedKmh;
  float    accM;
  int64_t  fixAt;
  // Publish bookkeeping
  bool     everPublished;
  bool     pending;            // something had to be published and could not be sent
  uint8_t  busAtLastPublish;   // policy::Bus
  bool     socPublishedKnown;
  float    socAtLastPublish;
  int64_t  lastPublishAt;
  bool     lastAtHome;         // home at the previous wake (GPS fix, or home SSID with Wi-Fi)
  // Cellular back-off
  uint8_t  cellFailStreak;
  bool     rescueOn;           // rescue charge running
  uint8_t  idleReports;        // policy::nextIdleReports
  uint16_t railRestS;          // how long the rail had been off before its latest switch-on, s (switchon::kRestUnknown)
  uint16_t resetRestS;         // same, for the switch-on that the last abnormal reset cut short
  int64_t  lastCellAttemptAt;
  // Wi-Fi fast reconnect (BSSID + channel of the home AP)
  bool     wifiCacheValid;
  uint8_t  bssid[6];
  int32_t  channel;
  // Wall clock
  bool     clockSynced;
  bool     clockAttempted;
  uint16_t quickRetriesFailed; // ...of which failed: cut short again, or not sent (saturates)
  int64_t  lastClockSyncAt;
  int64_t  lastClockAttemptAt;
  // Module battery
  bool     chargeOn;           // our buck as the last cycle left it (its EN is held through deep sleep)
  bool     batFilling;         // charge ceiling band: true = below the ceiling, the buck may go on
  // Crash loop guard
  uint8_t  crashStreak;        // abnormal resets since the last deep sleep
  // Counters
  uint32_t publishCount;
  uint32_t publishFailCount;   // attempts that failed (skipped attempts are not counted)
  uint32_t deadlineHits;
  uint32_t brownouts;
  uint32_t abnormalResets;
  // Diagnostics, published as such: the module is not reachable by cable once in the car
  uint8_t  lastAbnormalReason;  // esp_reset_reason_t of the last abnormal reset, 0 = none yet
  char     lteStage[10];        // where the last LTE session stopped ("" = none yet)
  int16_t  lteReg;              // last registration status seen
  int16_t  lteCsq;
  int16_t  lteHttp;             // last webhook answer (-1 failure, -2 server authentication not set up)
  uint32_t wifiMqttFails;       // home Wi-Fi joined, MQTT publish failed
};

extern PersistState g_st;

void stateLoadOrInit();

// Shift every stored timestamp by the same amount, the GPS trace's too: after the clock is set (time()
// starts from 0 at power-on and keeps running through deep sleep), or after time() went backwards.
void stateShiftTimestamps(int64_t deltaS);
