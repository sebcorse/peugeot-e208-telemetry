// e-2008 telemetry: one wake cycle per boot, deep sleep in between (docs/firmware.md, "Wake cycle").
//   1. listen to the car's CAN: asleep / awake / HV up, SOC from 0x5C3 (cannot transmit: D not wired)
//   2. charge the 18650 only while the HV system is up (and the cabin temperature allows it), up to its
//      ceiling: buck off at ~80 %, allowed again below ~70 % (battery read with the buck cut). Parked and
//      low: rescue charge from the car's 12 V, 2 h around midday
//   3. where are we: the latest GPS fix against the home point (the home SSID scan if WIFI_ENABLED). HV up:
//      the GPS runs for the whole cycle
//   4. publish only if something changed: LTE (+ GPS) + webhook (Wi-Fi + MQTT at home if WIFI_ENABLED)
//   5. HV up (car on): stay awake, listening to the CAN and the GPS, next cycle in a minute or at once on
//      a change. Fixes also feed the GPS trace (a point every 30 s once the car moved), sent with the next
//      report. While the car moves, the 4G stays up too, with a report every cycle ("live", config.h).
//      Otherwise deep sleep for a minute, 10 min with the cell low
#include <Arduino.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <math.h>
#include <sys/time.h>
#include <time.h>

#include "board.h"
#include "can_sniffer.h"
#include "config.h"
#include "diag_lte.h"
#include "geo.h"
#include "gps_l76k.h"
#include "log.h"
#include "net_cell.h"
#include "net_wifi.h"
#include "ota.h"
#include "payload.h"
#include "policy.h"
#include "power.h"
#include "secrets_select.h"
#include "state.h"
#include "switch_on.h"
#include "trace_store.h"

#ifndef HOME_LAT                                 // secrets.h without a home point: home/away never changes
#define HOME_LAT 0.0
#define HOME_LON 0.0
#endif
static const bool kHomeSet = HOME_LAT != 0.0 || HOME_LON != 0.0;

using policy::Bus;

static const policy::Config kPolicy = {
    SOC_DELTA_PCT,       HEARTBEAT_S,
    SLEEP_ASLEEP_S,      SLEEP_STILL_S,     SLEEP_MOVING_S, SLEEP_CHARGING_S,
    MOVING_KMH,          CHARGE_TEMP_MIN_C, CHARGE_TEMP_MAX_C,
    CELL_BACKOFF_BASE_S, CELL_BACKOFF_MAX_S,
    BAT_CHARGE_STOP_MV,  BAT_CHARGE_START_MV,
    BAT_LOW_MV,          BAT_LOW_CHARGE_S,  SLEEP_LOW_S,
    IDLE_GAP_S,          IDLE_GAP_LONG_S,   IDLE_REPORTS_FAST,
    LIVE_GAP_S,
};

static const policy::LiveConfig kLive = {
    LIVE_STILL_S, LIVE_MAX_S, LIVE_FAILS_MAX, LIVE_NO_NETWORK_MAX, LIVE_CRASHES_MAX, LIVE_PAUSE_S,
};

static const policy::RescueConfig kRescue = {
    RESCUE_START_MV,  RESCUE_STOP_MV,       RESCUE_MAX_S,       RESCUE_MIN_GAP_S,
    RESCUE_LOW_WAKES, RESCUE_FROM_HOUR_UTC, RESCUE_TO_HOUR_UTC,
};

#if CAR_TEST
static const policy::Config kPolicyCarTest = {
    SOC_DELTA_PCT,       CAR_TEST_HEARTBEAT_S,
    CAR_TEST_SLEEP_S,    CAR_TEST_SLEEP_S,  CAR_TEST_SLEEP_S, CAR_TEST_SLEEP_S,
    MOVING_KMH,          CHARGE_TEMP_MIN_C, CHARGE_TEMP_MAX_C,
    CELL_BACKOFF_BASE_S, CELL_BACKOFF_MAX_S,
    BAT_CHARGE_STOP_MV,  BAT_CHARGE_START_MV,
    BAT_LOW_MV,          BAT_LOW_CHARGE_S,  SLEEP_LOW_S,
    CAR_TEST_SLEEP_S,    CAR_TEST_SLEEP_S,  IDLE_REPORTS_FAST,
    LIVE_GAP_S,
};
#endif
static const policy::Config* s_pol = &kPolicy;   // kPolicyCarTest during a car test
static bool s_otaConfirm = false;                // this image is on trial: a publish confirms it
static bool s_gpsCont = false;                   // car started: GPS running for the whole cycle...
static uint32_t s_gpsAtMs = 0;                   // ...since then
static bool s_gpsFound = false;                  // ...it has given a position
static bool s_gpsTalks = true;                   // ...it says something, position or not

// Live: the 4G session kept up from one cycle to the next. In millis(): a deep sleep ends it.
static uint32_t s_linkAtMs = 0;                  // when the session came up
static uint8_t  s_linkFails = 0;                 // reports in a row it could not carry, registered on the network
static uint8_t  s_linkNoNetwork = 0;             // same, not registered: a dead zone
static uint32_t s_movedAtMs = 0;                 // the car was switched on, or last seen to have moved...
static bool     s_movedKnown = false;            // ...since this boot
static uint32_t s_manifestAtMs = 0;              // firmware manifest last read
// A brown-out cut a report short at the wake before last: this one may try again at once (policy::quickRetryAtBoot).
static bool     s_quickRetryNow = false;

enum class Outcome : uint8_t { Skipped, Failed, Published };

// Worst case ~880 bytes + a full GPS trace (48 x ~31) + the raw CAN frames (9 x ~25): ~2620. MQTT buffer 3328.
static char s_json[3072];
// Raw CAN frames of this wake, for the report: filled by the first listen of the cycle.
static canraw::Frames s_canRaw;
static const uint16_t kCanRawIds[] = CAN_RAW_IDS;

static int64_t nowS() { return static_cast<int64_t>(time(nullptr)); }

// Clock from the GPS (no NTP without Wi-Fi): set when it never was, or when the RTC drifted by more than
// CLOCK_GPS_MAX_SKEW_S through deep sleep. The stored timestamps follow, as after NTP.
static void clockFromGps(const gps::Fix& f) {
  if (!f.utcValid) return;
  const int64_t delta = f.utc - nowS();
  if (g_st.clockSynced && delta >= -CLOCK_GPS_MAX_SKEW_S && delta <= CLOCK_GPS_MAX_SKEW_S) return;
  timeval tv{};
  tv.tv_sec = static_cast<time_t>(f.utc);
  settimeofday(&tv, nullptr);
  stateShiftTimestamps(delta);
  g_st.clockSynced = true;
  g_st.clockAttempted = true;
  g_st.lastClockSyncAt = f.utc;
  LOGF("GPS: clock set, stored timestamps shifted by %lld s", static_cast<long long>(delta));
}

// Returns true if the fix also became a point of the GPS trace.
static bool storeFix(const gps::Fix& f) {
  clockFromGps(f);                         // first: fixAt below is then on the new time base
  if (!s_gpsFound) {
    s_gpsFound = true;
    s_movedAtMs = millis();                // the car may have been on its way for minutes: only now can we tell
  }
  g_st.fixKnown = true;
  g_st.lat = f.lat;
  g_st.lon = f.lon;
  g_st.speedKmh = f.speedKmh;
  g_st.accM = f.accM;
  g_st.fixAt = nowS();
  return trace::add(traceStore(), g_st.fixAt, f.lat, f.lon, f.accM, f.speedValid, f.speedKmh, traceConfig());
}

// Home or away for a position. No home point: as it was.
static bool homeAt(bool atHome, double lat, double lon) {
  if (!kHomeSet) return atHome;
  return geo::nextAtHome(atHome, geo::distanceM(lat, lon, HOME_LAT, HOME_LON), HOME_ENTER_M, HOME_LEAVE_M);
}

// From the latest fix. No fix yet: as it was. The car cannot move without its HV up, when the GPS runs.
static bool homeFromFix(bool atHome) { return g_st.fixKnown ? homeAt(atHome, g_st.lat, g_st.lon) : atHome; }

// Seconds elapsed. A clock that went backwards counts as "very long ago": a heartbeat or a retry is
// better than a back-off frozen for years.
static uint32_t since(int64_t then, int64_t now) {
  if (now < then) return 0xFFFFFFFFu;
  const int64_t d = now - then;
  return d > 0xFFFFFFFFLL ? 0xFFFFFFFFu : static_cast<uint32_t>(d);
}

static void notePublished(Bus bus, bool atHome) {
  g_st.idleReports = policy::nextIdleReports(g_st.idleReports, bus, static_cast<Bus>(g_st.busAtLastPublish));
  g_st.everPublished = true;
  g_st.pending = false;
  g_st.busAtLastPublish = static_cast<uint8_t>(bus);
  g_st.socPublishedKnown = g_st.socKnown;
  g_st.socAtLastPublish = g_st.socPct;
  g_st.lastPublishAt = nowS();
  g_st.lastAtHome = atHome;
  g_st.publishCount++;
  trace::clear(traceStore(), traceConfig());   // its points went with this report
}

static bool liveAllowed() {
  return LIVE_ENABLED && policy::liveAllowed(g_st.liveCrashes, since(g_st.liveCrashAt, nowS()), kLive);
}

// The car is on and the GPS has not given its first position yet: what it has half received would be lost with its
// supply, which goes with the 1 s of sleep between two cycles, and with the modem's switch-off (config.h,
// GPS_SEARCH_MAX_S). A receiver that says nothing at all is better off started again.
static bool gpsSearching() {
  return liveAllowed() && s_gpsCont && !s_gpsFound && s_gpsTalks && millis() - s_gpsAtMs < GPS_SEARCH_MAX_S * 1000u;
}

// May the 4G session stay up until the next report? Not with the memory running low: a leak that a restart every
// minute would hide must end in a fresh start, not in a crash.
static bool liveGoesOn(bool carOn, bool cellOk) {
  const uint32_t t = millis();
  const bool ready = carOn && s_gpsCont && cellOk && esp_get_free_heap_size() >= LIVE_MIN_HEAP;
  uint32_t stillS = 0xFFFFFFFFu;
  if (s_movedKnown) stillS = gpsSearching() ? 0 : (t - s_movedAtMs) / 1000u;   // no position yet: it may be moving
  return policy::keepLive(policy::Live{liveAllowed(), ready, netcell::connected(), s_linkFails, s_linkNoNetwork, stillS,
                                       (t - s_linkAtMs) / 1000u},
                          kLive);
}

// Modem off, and its rail, the GPS supply too: receiver lines released first, GPS restarted after if the car is still
// on (its backup supply keeps the ephemeris: hot start). Nothing to do with the modem already off.
static void closeLink(bool gpsGoesOn) {
  if (!netcell::powered()) return;
  if (s_gpsCont) gps::stop();
  netcell::down();
  s_gpsCont = s_gpsCont && gpsGoesOn;
  if (!s_gpsCont) return;
  power::gpsRailOn();
  delay(GPS_RAIL_SETTLE_MS);
  switchon::step(switchon::kGps);
  gps::start();
  s_gpsTalks = true;
}

// The cell and the car at this wake, as the report and the 4G session need them.
struct Supply {
  bool     chargeOn;      // our buck on: the car charges us, or the rescue charge
  bool     carSupplies;   // HV up
  uint16_t vbat;
  bool     cellOk;        // rail, GPS and modem allowed (policy::cellAllows4g)
};

// LTE session: every report without Wi-Fi (with it: away from home, or home Wi-Fi seen but not joinable).
// Always with the position, at home too: a GPS window, or the GPS already running while the car is on, just
// read. HTTPS POST of the state to the Home Assistant webhook. atHome follows a fresh fix (no Wi-Fi), so that the
// report says where the car is now. The session stays up while the car moves (liveGoesOn), and the next report uses it.
static Outcome publishCell(Bus bus, const Supply& sup, bool afterBrownout, bool& atHome, bool& speedKnown,
                           float& speedKmh) {
  const bool chargeOn = sup.chargeOn;
  const bool carSupplies = sup.carSupplies;
  const uint16_t vbat = sup.vbat;
  const bool batteryOk = sup.cellOk;
  const bool resumed = netcell::connected();   // live: the session of an earlier report
  // No back-off while the car is up (charging or driving), even with our buck held off by the ceiling. The
  // rescue charge is no such reason: the car is parked, without coverage nothing has changed. A report that a
  // brown-out cut short at the wake before last: tried again now, once, whatever the back-off (setup()).
  const bool quickNow = s_quickRetryNow;
  s_quickRetryNow = false;
  const bool backoffNormal = policy::cellAttemptAllowed(carSupplies, g_st.cellFailStreak,
                                                        since(g_st.lastCellAttemptAt, nowS()), *s_pol);
  const bool backoffOk = backoffNormal || quickNow;
  // Diagnostic build: a trial goes ahead after a brown-out and through the back-off (that is its point).
  const bool trial = diag::inTrial();
  const bool brownoutSkip = afterBrownout && !trial;
  const bool backoffSkip = !backoffOk && !trial;
  if (brownoutSkip || !batteryOk || backoffSkip || power::secondsLeft() < CELL_RESERVE_S + 30) {
    LOGF("LTE: skipped (%s)", brownoutSkip ? "this boot follows a brown-out"
                              : !batteryOk  ? "battery low"
                              : backoffSkip ? "back-off, no coverage lately"
                                            : "cycle deadline too close");
    return Outcome::Skipped;
  }
  // Would the rescue charge work? Checked with each report sent while the car is asleep, before anything else
  // loads the cell (config.h, CHARGE_TEST_MS). Not at a wake whose session is skipped: that can be every minute. Nor
  // with the modem already on.
  int16_t chargeTestMv = kNoChargeTest;
  if (bus == Bus::Asleep && !chargeOn && vbat != 0 && !trial && !resumed) {
    power::setCharge(true);
    delay(CHARGE_TEST_MS);
    chargeTestMv = static_cast<int16_t>(static_cast<int32_t>(power::batteryMv()) - vbat);
    power::setCharge(false);
    LOGF("charge test, car asleep: %+d mV", static_cast<int>(chargeTestMv));
  }
  // Counted as a failure until proven otherwise: a crash or a brown-out from here on, the GPS switch-on
  // included (with a wake a minute it would come back every other minute), still backs off. Not while the car
  // supplies us: no back-off then, and a dead zone on the road must not hold back, for hours, the report of the
  // car being parked. Nor when that report goes through the session of the trip, which may have gone stale: the
  // next wake then tries again with the modem from scratch. A retry finishes an attempt that was counted already.
  // The attempt under way stays in RTC memory until it ends: a brown-out that cuts it short arms the retry.
  const bool quickRetry = quickNow && !backoffNormal;   // the back-off alone would have held it
  g_st.cellAttempt = quickRetry ? policy::kAttemptQuick : policy::kAttemptNormal;
  if (quickRetry) {
    if (g_st.quickRetries < 0xFFFF) g_st.quickRetries++;
    LOGF("LTE: report tried again a minute after the brown-out that cut it short (switch-on %s, rail off %u s)",
         switchon::stepName(g_st.resetStep), static_cast<unsigned>(g_st.resetRestS));
  }
  g_st.lastCellAttemptAt = nowS();
  if (carSupplies || resumed) g_st.cellFailStreak = 0;
  else if (!quickRetry && g_st.cellFailStreak < 250) g_st.cellFailStreak++;
  // One radio at a time: the GPS first, then the modem.
  // Diagnostic build: a trial of variant kAway runs the away cycle at home, GPS window included. Its fix
  // stays out of the state, the trace and the report, which play no part in the electrical cycle: at home
  // an outlier would make the box leave home (end of the trials), and HA would draw a trip from the jitter.
  const bool awayTrial = diag::forceGps();
  const bool wantGps = !trial || awayTrial;   // a trial's retry is the bare 4G session (diag_core.h)
  // The car is up but our buck is held off by the ceiling: on for the whole session anyway (rail, GPS,
  // modem), so that its 5 V feeds the charger while the rail and the modem draw their peaks from the cell. Not for a
  // session kept up: the ceiling would not hold through a whole trip.
  const bool boost = carSupplies && !chargeOn && !resumed;
  if (boost) power::setCharge(true);
  gps::Fix f{};
  if (s_gpsCont) {
    // Running since the start of the cycle (car started): a hot start needs a few seconds. Without a
    // fix by then, the report goes without it; the awake wait keeps looking for the next one.
    f = gps::acquire(GPS_CONT_WAIT_MS);
  } else if (wantGps) {
    // The L76K is supplied by the modem rail (IO12, Q7 -> Q11): rail on, modem still off (no PWRKEY). With the
    // rail off the GPS has no supply at all, except on USB, whose VBUS holds the rail on.
#if DIAG_LTE
    diag::gpsRailOn();                     // variant kAway: this is the trial's switch-on, measured
#else
    power::gpsRailOn();
#endif
    delay(GPS_RAIL_SETTLE_MS);
    switchon::step(switchon::kGps);
    diag::step(diagcore::kGpsSearch);
    gps::start();
    f = gps::acquire(GPS_FIX_TIMEOUT_MS);
#if !WIFI_ENABLED
    // Parked, the car cannot have left or come back by itself: a first fix far off is more likely, now that every
    // report brings one. The receiver gets GPS_CONFIRM_MS to settle and the last fix decides; none in the second
    // half of that time: no fix (the first ones after acquire() repeat the same one). A car towed away still shows.
    if (f.valid && !awayTrial && homeAt(atHome, f.lat, f.lon) != atHome) {
      const uint32_t t0 = millis();
      uint32_t lastMs = 0;
      for (; millis() - t0 < GPS_CONFIRM_MS; delay(10)) {
        gps::Fix g = f;
        g.utcValid = false;                // a time that is not this fix's own would shift the clock
        if (!gps::poll(g)) continue;
        f = g;
        lastMs = millis() - t0;
      }
      if (lastMs < GPS_CONFIRM_MS / 2) f.valid = false;
    }
#endif
    gps::stop();
    diag::noteGps(f.valid, f.waitedMs);
  }
  if (wantGps) {
    LOGF("GPS: %s after %u ms, %u used, %u in view, %u strong, best %u dB-Hz, %u NMEA chars%s",
         f.valid ? "fix" : "no fix", static_cast<unsigned>(f.waitedMs), static_cast<unsigned>(f.sats),
         static_cast<unsigned>(f.view), static_cast<unsigned>(f.strong), static_cast<unsigned>(f.snrMax),
         static_cast<unsigned>(f.chars), s_gpsCont ? " (running since the cycle start)" : "");
  }
  if (f.valid && !awayTrial) {
    storeFix(f);
    speedKnown = f.speedValid;
    speedKmh = f.speedKmh;
#if !WIFI_ENABLED
    const bool home = homeFromFix(atHome);
    if (home != atHome) LOGF("location: %s (GPS)", home ? "back home" : "left home");
    atHome = home;
#endif
  }
  const uint32_t leftNow = power::secondsLeft();
  if (leftNow < CELL_RESERVE_S + 30) {
    LOGF("LTE: skipped (cycle deadline too close)");
    if (!s_gpsCont) power::modemSafe();    // the GPS window left the rail on (kept for a running GPS)
    if (boost) power::setCharge(false);
    if (quickRetry && g_st.quickRetriesFailed < 0xFFFF) g_st.quickRetriesFailed++;
    g_st.cellAttempt = policy::kAttemptNone;
    return Outcome::Skipped;
  }
  uint32_t budgetMs = (leftNow - CELL_RESERVE_S) * 1000u;
  if (budgetMs > CELL_SESSION_BUDGET_MS) budgetMs = CELL_SESSION_BUDGET_MS;

  const netcell::Status cs = netcell::up(budgetMs);
  if (!resumed) {
    s_linkAtMs = millis();
    s_linkFails = 0;
    s_linkNoNetwork = 0;
  }
  diag::noteSession(cs.csq, cs.up ? cs.ms : 0);
  strncpy(g_st.lteStage, cs.stage != nullptr ? cs.stage : "?", sizeof(g_st.lteStage) - 1);
  g_st.lteStage[sizeof(g_st.lteStage) - 1] = '\0';
  g_st.lteReg = static_cast<int16_t>(cs.reg);
  g_st.lteCsq = cs.csq;
  g_st.lteHttp = -1;
  LOGF("LTE: %s after %u ms (stage %s, reg %d, CSQ %d)%s", cs.up ? "up" : "FAILED",
       static_cast<unsigned>(cs.ms), cs.stage, cs.reg, static_cast<int>(cs.csq), boost ? ", buck on" : "");

  bool published = false;
  bool installed = false;
  if (cs.up) {
    const PayloadIn in{bus, chargeOn, vbat, chargeTestMv, atHome, false, cs.csq, resumed, nowS(),
                       static_cast<uint32_t>(millis()), trial ? nullptr : &f, &s_canRaw};
    if (buildPayload(s_json, sizeof(s_json), in) > 0) {
      diag::appendJson(s_json, sizeof(s_json));   // diagnostic build: the trial records ("dg")
      const int code = netcell::httpsPostJson(WEBHOOK_URL, s_json);
      diag::noteHttp(code);
      g_st.lteHttp = static_cast<int16_t>(code);
      published = code >= 200 && code < 300;
      LOGF("LTE: webhook answered HTTP %d (%u bytes, %u trace points)", code,
           static_cast<unsigned>(strlen(s_json)), static_cast<unsigned>(traceStore().n));
    }
    if (published) {
      g_st.cellAttempt = policy::kAttemptNone;   // the report is through: a reset from here on cuts none short
      if (s_otaConfirm && !OTA_TEST_NEVER_CONFIRM && ota::markValid()) {
        power::restartInsteadOfSleep(false);
        s_otaConfirm = false;
      }
#if OTA_LTE
      // Live: now and then only (twice the data of the report), and once the car is switched off.
      if (!resumed || bus != Bus::HvUp || millis() - s_manifestAtMs >= OTA_LIVE_GAP_S * 1000u) {
        g_st.live = false;                       // a download that ends badly is no fault of this mode
        const uint32_t t0 = millis();
        installed = ota::applyFromLte(vbat);
        s_manifestAtMs = millis();
        s_movedAtMs += millis() - t0;            // minutes without a look at the GPS: the car did not stand still
      }
#endif
    }
  }
  if (published) s_linkFails = s_linkNoNetwork = 0;
  else if (cs.registered) s_linkFails++;       // both far from their maximum: the session ends long before
  else s_linkNoNetwork++;
  const bool carOn = bus == Bus::HvUp;
  if (installed || !liveGoesOn(carOn, batteryOk)) closeLink(carOn && !installed);
  if (boost) power::setCharge(false);
  if (published) g_st.cellFailStreak = 0;
  if (quickRetry && !published && g_st.quickRetriesFailed < 0xFFFF) g_st.quickRetriesFailed++;
  g_st.cellAttempt = policy::kAttemptNone;
  if (installed) {
    diag::endTrial(true);
    notePublished(bus, atHome);            // the restart into the new version keeps this memory
#if LOG_ENABLED
    Serial.flush();
#endif
    ESP.restart();
  }
  return published ? Outcome::Published : Outcome::Failed;
}

static int busRank(Bus b) { return b == Bus::HvUp ? 2 : (b == Bus::Awake ? 1 : 0); }

// Between two cycles, awake instead of asleep: car on (HV up), or a car test. CPU slowed down, CAN
// listened to, the running GPS read and its fixes kept for the next report (fix_age_s tells their age).
// Returns after `seconds`, or at once for a new cycle: the car woke up further, it went down for
// DRIVE_OFF_SNIFFS listens in a row (switched off), or a fix moved home/away (no Wi-Fi). The CPU is back at full speed
// then: live, the next cycle follows at once, and may raise the modem's rail.
static void awakeWait(uint32_t seconds, Bus busNow, bool atHome) {
  power::extendDeadline(seconds + 60);
  LOGF("awake %u s, listening to the CAN%s", static_cast<unsigned>(seconds), s_gpsCont ? ", GPS running" : "");
#if LOG_ENABLED
  Serial.flush();
#endif
  const uint32_t cpuMhz = getCpuFrequencyMhz();
  setCpuFrequencyMhz(80);
  power::canTransceiver(true);
  if (s_gpsCont) gps::drop();
  const uint32_t chars0 = gps::chars();
  const uint32_t t0 = millis();
  uint32_t fixes = 0;
  uint32_t points = 0;
  uint8_t downs = 0;
  while (millis() - t0 < seconds * 1000u) {
    const can::Snapshot snap = can::sniff(CAN_PROBE_MS, CAN_WINDOW_MS);
    if (s_gpsCont) {
      gps::Fix f{};
      if (gps::poll(f)) {
        if (storeFix(f)) points++;
        fixes++;
#if !WIFI_ENABLED
        if (homeFromFix(atHome) != atHome) {
          LOGF("GPS: %s, new cycle now", atHome ? "left home" : "back home");
          break;
        }
#endif
      }
    }
    const Bus b = snap.bmsSeen ? Bus::HvUp : (snap.frames > 0 ? Bus::Awake : Bus::Asleep);
    if (busRank(b) > busRank(busNow)) {
      LOGF("CAN: the car woke up (%s), new cycle now", policy::busName(b));
      break;
    }
    if (busRank(b) < busRank(busNow)) {
      if (++downs >= DRIVE_OFF_SNIFFS) {
        LOGF("CAN: bus %s, new cycle now", policy::busName(b));
        break;
      }
    } else {
      downs = 0;
    }
    delay(200);
  }
  power::canTransceiver(false);
  setCpuFrequencyMhz(cpuMhz);
  if (s_gpsCont) {
    if (millis() - t0 >= 5000) s_gpsTalks = gps::chars() != chars0;   // several sentences a second
    LOGF("GPS: %u fixes during the wait, %u new trace points (%u waiting)", static_cast<unsigned>(fixes),
         static_cast<unsigned>(points), static_cast<unsigned>(traceStore().n));
  }
}

// One cycle: the five steps above. It ends in deep sleep, except live: it then returns, and setup() runs the next one.
static void cycle(bool afterBrownout) {
  const uint32_t startMs = millis();
  const int64_t wakeAt = nowS();
  g_st.lastWakeAt = wakeAt;

  // Our buck off until the battery has been read: under charge the cell reads tens of mV high, several
  // points near the ceiling. The CAN listen below gives it most of BAT_REST_MS to settle.
  const bool wasCharging = g_st.chargeOn;
  power::setCharge(false);
  if (wasCharging) diag::vbusGone();         // diagnostic build: VBUS held the modem rail on too
  g_st.chargeOn = false;
  const uint32_t chargeCutAtMs = millis();

  if (g_st.crashStreak >= CRASH_STREAK_SAFE_MODE) {
    LOGF("SAFE MODE: %u abnormal resets in a row, this wake does nothing (buck off)",
         static_cast<unsigned>(g_st.crashStreak));
    power::deepSleep(SAFE_MODE_SLEEP_S);     // clears the streak: the next wake tries again
  }

  // 1) Listen to the car (with the HV up, up to CAN_RAW_WINDOW_MS for the raw frames of the report)
  canraw::init(s_canRaw, kCanRawIds, static_cast<uint8_t>(sizeof(kCanRawIds) / sizeof(kCanRawIds[0])));
  power::canTransceiver(true);
  // CPU at 80 MHz while it only listens, as in awakeWait(): most of a silent wake. Back up before anything
  // else, the rail's soft start above all (its pulses are validated at full speed only).
  const uint32_t cpuMhz = getCpuFrequencyMhz();
  setCpuFrequencyMhz(80);
  const can::Snapshot snap = can::sniff(CAN_PROBE_MS, CAN_WINDOW_MS, &s_canRaw, CAN_RAW_WINDOW_MS);
  setCpuFrequencyMhz(cpuMhz);
  power::canTransceiver(false);
  const Bus bus = snap.bmsSeen ? Bus::HvUp : (snap.frames > 0 ? Bus::Awake : Bus::Asleep);
  if (snap.bmsSeen) {
    g_st.socKnown = true;
    g_st.socPct = snap.bms.socPct;
    g_st.packV = snap.bms.packVValid ? snap.bms.packV : NAN;
    g_st.socAt = wakeAt;
  }
  if (snap.tempSeen) {
    g_st.cabinKnown = true;
    g_st.cabinC = snap.cabinC;
    g_st.cabinAt = wakeAt;
  }
  LOGF("CAN: bus %s, %u frames in %u ms%s", policy::busName(bus), static_cast<unsigned>(snap.frames),
       static_cast<unsigned>(snap.listenMs), snap.driverOk ? "" : " (driver error)");
  if (snap.bmsSeen) LOGF("CAN: SOC %.1f %%, pack %.1f V", snap.bms.socPct, snap.bms.packV);
  if (s_canRaw.seen > 0) {
    LOGF("CAN: %u of %u frames kept for the report", static_cast<unsigned>(s_canRaw.seen),
         static_cast<unsigned>(s_canRaw.nIds));
  }

  // 2) Charge the 18650 only while the car is active and the cabin temperature allows it, and only up
  // to its ceiling. The battery is read at rest: buck cut for BAT_REST_MS if it was on.
  if (wasCharging) {
    const uint32_t rested = millis() - chargeCutAtMs;
    if (rested < BAT_REST_MS) delay(BAT_REST_MS - rested);
  }
  const uint16_t vbat = power::batteryMv();
  const bool carSupplies = policy::chargeAllowed(bus, snap.tempSeen ? snap.cabinC : NAN, *s_pol);
  g_st.batFilling = policy::nextFilling(g_st.batFilling, vbat, *s_pol);
  // Parked and low: rescue charge from the car's 12 V (config.h). Its end is reported: the cell's voltage says
  // what it gave.
  policy::Rescue rescue{g_st.rescueOn, g_st.rescueLowWakes, g_st.rescueCount, g_st.rescueAt};
  const bool rescueWasOn = rescue.on;
  const bool rescueOn = policy::rescueStep(rescue, bus, vbat, g_st.clockSynced, wakeAt, kRescue);
  g_st.rescueOn = rescue.on;
  g_st.rescueLowWakes = rescue.lowWakes;
  g_st.rescueCount = rescue.count;
  g_st.rescueAt = rescue.startedAt;
  if (rescueWasOn && !rescueOn) g_st.pending = true;
  const bool chargeOn = policy::wantCharge(carSupplies, g_st.batFilling, vbat) || rescueOn;
  power::setCharge(chargeOn);
  g_st.chargeOn = chargeOn;
  if (!chargeOn) g_st.chargeSince = 0;
  else if (!wasCharging || g_st.chargeSince == 0) g_st.chargeSince = wakeAt > 0 ? static_cast<uint32_t>(wakeAt) : 1u;
  LOGF("battery %u mV%s, %s | charge %s", static_cast<unsigned>(vbat),
       wasCharging ? " (buck cut for the reading)" : "",
       g_st.batFilling ? "below its ceiling" : "at its ceiling",
       rescueOn ? "on (rescue)" : (chargeOn ? "on" : "off"));
  // Low cell: neither the rail nor the radios until it has recovered, even with the car on. A brown-out there
  // would stop the charge, and three in a row for an hour.
  const bool cellOk = policy::cellAllows4g(vbat, carSupplies && chargeOn,
                                           chargeOn ? since(g_st.chargeSince, wakeAt) : 0, *s_pol);
  // Rail off: its capacitors topped up, so that no switch-on starts with them empty (power::railTopUp()). The cell good
  // enough, as for a switch-on; not on a boot that follows an abnormal reset (brown-out, crash, watchdog), as for the
  // retry; paused after a reset in a top-up, until a switch-on gets through (switch_on.h). None in the diagnostic build
  // (platformio.ini): its trials measure switch-ons after a rest.
  if (RAIL_TOPUP && cellOk && g_st.crashStreak == 0 && !g_st.topUpPaused) power::railTopUp();

  // 3) Where are we? Without Wi-Fi: the latest fix (the awake wait keeps it while the car is on, a
  // publish below may bring a fresher one). With it: the home SSID, cached channel only (~0.3 s), all
  // channels to confirm a departure.
  const bool critical = vbat != 0 && vbat < BAT_CRITICAL_MV && !chargeOn;
  // Car started (HV up): GPS kept running for the whole cycle, Wi-Fi, modem session and awake wait included (the
  // car supplies: one radio at a time is not needed then). Only the deep sleep between cycles cuts it; live, there is
  // none and it is already running. Not on the boot that follows a brown-out, as for the modem: the same rail raised
  // again at once could lead to three resets in a row, an hour with our buck off.
  if (bus == Bus::HvUp && !critical && cellOk && !afterBrownout && !s_gpsCont) {
    // power::gpsRailOn() starts the rail softly. Our buck on for that moment if the ceiling holds it off: its 5 V
    // reaches the charger only (docs/hardware.md, "Wiring"), not the rail.
    if (carSupplies && !chargeOn) power::setCharge(true);
    power::gpsRailOn();
    delay(GPS_RAIL_SETTLE_MS);
    if (carSupplies && !chargeOn) power::setCharge(false);
    switchon::step(switchon::kGps);
    gps::start();
    s_gpsCont = true;
    s_gpsAtMs = millis();
    s_gpsFound = false;
    s_gpsTalks = true;
    LOGF("GPS: running for the cycle (car started)");
  }
  bool atHome = g_st.lastAtHome;
  bool locationChanged = false;
  if (!critical) {
#if WIFI_ENABLED
    atHome = netwifi::homeVisible(g_st.lastAtHome);
#else
    atHome = homeFromFix(g_st.lastAtHome);
#endif
    locationChanged = atHome != g_st.lastAtHome;
    if (locationChanged) LOGF("location: %s", atHome ? "back home" : "left home");
  }

  // Diagnostic build: at home, while the car does not supply us, every wake is a 4G trial. Never in the
  // production build, and never before the new version is confirmed: that session stays the production one (a
  // reset in it rolls back).
  const bool batteryOnly = bus != Bus::HvUp && !chargeOn && atHome;
  const bool trial = !critical && diag::trialNow(batteryOnly, vbat);

  // 4) Publish if something changed. Moving? The trace says so: it starts again after each report, and gains points as
  // the car goes. Fast enough, for in a garage the GPS wanders and makes some too.
  const bool moved = bus == Bus::HvUp && trace::fastestKmh(traceStore()) >= LIVE_MIN_KMH;
  if (moved || (bus == Bus::HvUp && static_cast<Bus>(g_st.busAtLastPublish) != Bus::HvUp)) {
    s_movedAtMs = millis();
    s_movedKnown = true;
  }
  const policy::PublishState ps{g_st.everPublished,     g_st.pending,
                                bus,                    static_cast<Bus>(g_st.busAtLastPublish),
                                locationChanged,
                                g_st.socKnown,          g_st.socPct,
                                g_st.socPublishedKnown, g_st.socAtLastPublish,
                                since(g_st.lastPublishAt, wakeAt),
                                policy::stayAwake(bus, critical),
                                g_st.idleReports,
                                moved && liveAllowed()};
  const bool wantPublish = policy::shouldPublish(ps, *s_pol);
  // First boot after an update: confirmed only by a publish, else the next reset (this cycle's deep
  // sleep and the car-on hop included) makes the bootloader return to the previous version.
  s_otaConfirm = ota::pendingVerify();
  if (s_otaConfirm) {
    LOGF("OTA: version %s on trial, a publish confirms it", FW_VERSION);
    power::restartInsteadOfSleep(true);
  }
  bool speedKnown = false;
  float speedKmh = 0.0f;
  bool reported = false;
  const Supply sup{chargeOn, carSupplies, vbat, cellOk};

  if (critical) {
    LOGF("battery critical: radios skipped");
    if (wantPublish) g_st.pending = true;
  } else if (policy::shouldBringLinkUp(wantPublish, bus, s_gpsCont) || s_otaConfirm || trial) {
    Outcome out = Outcome::Skipped;
    bool noted = false;
#if WIFI_ENABLED
    if (atHome && !BENCH_FORCE_LTE && netwifi::connect(WIFI_CONNECT_TIMEOUT_MS)) {
      const uint32_t retryS = g_st.clockSynced ? CLOCK_SYNC_EVERY_S : CLOCK_RETRY_S;
      if (!g_st.clockAttempted || since(g_st.lastClockAttemptAt, nowS()) >= retryS) {
        netwifi::syncClock(NTP_TIMEOUT_MS);
      }
      const PayloadIn in{bus, chargeOn, vbat, kNoChargeTest, true, true, netwifi::rssi(), false, nowS(),
                         static_cast<uint32_t>(millis()), nullptr, &s_canRaw};
      String manifest;
      if (buildPayload(s_json, sizeof(s_json), in) > 0) {
        out = netwifi::publish(MQTT_TOPIC_STATE, s_json, &manifest) ? Outcome::Published : Outcome::Failed;
      }
      if (out == Outcome::Published) {
        if (s_otaConfirm && !OTA_TEST_NEVER_CONFIRM && ota::markValid()) {
          power::restartInsteadOfSleep(false);
          s_otaConfirm = false;
        }
        notePublished(bus, atHome);          // now: the restart into a new version keeps this memory
        noted = true;
        if (ota::applyFromWifi(manifest, vbat)) {
          netwifi::off();
#if LOG_ENABLED
          Serial.flush();
#endif
          ESP.restart();
        }
      }
      netwifi::off();
      if (out == Outcome::Failed) {          // joined but the broker was not reached: weak signal at the car
        g_st.wifiMqttFails++;
        LOGF("Wi-Fi joined but MQTT failed: LTE instead");
        out = publishCell(bus, sup, afterBrownout, atHome, speedKnown, speedKmh);
      }
    } else {
      netwifi::off();
      out = publishCell(bus, sup, afterBrownout, atHome, speedKnown, speedKmh);
    }
#else
    out = publishCell(bus, sup, afterBrownout, atHome, speedKnown, speedKmh);
#endif
    if (trial) diag::endTrial(out == Outcome::Published);
    if (out == Outcome::Published) {
      reported = true;
      if (!noted) notePublished(bus, atHome);
    } else if (wantPublish) {
      g_st.pending = true;
      if (out == Outcome::Failed) g_st.publishFailCount++;
    }
  }
#if WIFI_ENABLED
  else if (!critical) {
    netwifi::off();                          // the location scan started the radio
  }
#endif
  g_st.lastAtHome = atHome;

  // 5) Car on: stay awake (the car supplies us), next cycle in DRIVE_WAIT_S or at once on a change.
  // Otherwise deep sleep until the next wake.
  const bool carOn = policy::stayAwake(bus, critical);
  // Someone at the car: it may have been started during the minute the report took. Look again at once.
  const bool lookAgain = bus == Bus::Awake && reported;
  // Diagnostic build: the trial schedule sets the sleep (how long the rail stays off) while it runs.
  const uint32_t sleepS =
      diag::sleepS(batteryOnly, vbat,
                   lookAgain ? SLEEP_LOOK_AGAIN_S
                             : policy::nextSleepS(bus, carSupplies, !atHome, speedKnown, speedKmh,
                                                  !cellOk && !chargeOn, *s_pol));
  // Standing still for a while, switched off, too many failures...: 4G off. Our buck on for the moment the rail goes up
  // again for the GPS, as in step 3.
  if (netcell::powered() && !liveGoesOn(carOn, cellOk)) {
    const bool boost = carSupplies && !chargeOn;
    if (boost) power::setCharge(true);
    closeLink(carOn && cellOk);
    if (boost) power::setCharge(false);
  }
  // No 1 s of sleep either for a GPS that has not found its first position, 4G or not. A version on trial keeps its
  // rule: a report, or back to the previous one.
  const bool searching =
      carOn && cellOk && !s_otaConfirm && gpsSearching() && esp_get_free_heap_size() >= LIVE_MIN_HEAP;
  if (netcell::connected() || searching) {
    // Found set at the next boot if this mode ends badly. A search only once past GPS_SEARCH_LIVE_S: before, the receiver
    // may just not have been read yet (one cycle in two while charging), and the next cycle may start the modem afresh.
    g_st.live = netcell::connected() || millis() - s_gpsAtMs >= GPS_SEARCH_LIVE_S * 1000u;
    const uint32_t usedS = (millis() - startMs) / 1000u;
    LOGF("live: 4G %s%s | charge %s | %s", netcell::connected() ? "kept up" : "off",
         searching ? ", GPS looking for its first position" : "", chargeOn ? "on" : "off", atHome ? "home" : "away");
    awakeWait(usedS + LIVE_WAIT_MIN_S < LIVE_PERIOD_S ? LIVE_PERIOD_S - usedS : LIVE_WAIT_MIN_S, bus, atHome);
    return;
  }
  g_st.live = false;
  LOGF("%s %u s | charge %s | %s | awake %lu ms", carOn ? "car on, awake" : "sleep",
       static_cast<unsigned>(carOn ? DRIVE_WAIT_S : sleepS), chargeOn ? "on" : "off", atHome ? "home" : "away",
       static_cast<unsigned long>(millis()));
#if CAR_TEST
  if (s_pol == &kPolicyCarTest && (vbat == 0 || vbat >= CAR_TEST_AWAKE_MIN_MV || carSupplies)) {
    awakeWait(sleepS, bus, atHome);
    if (s_gpsCont) gps::stop();              // lines released before the rail goes down
    power::deepSleep(1);                     // a 1 s hop: the next cycle starts as a timer wake
  }
#endif
  if (carOn) {
    awakeWait(DRIVE_WAIT_S, bus, atHome);
    if (s_gpsCont) gps::stop();              // lines released before the rail goes down
    power::deepSleep(1);                     // a 1 s hop: the next cycle starts as a timer wake
  }
  if (s_gpsCont) gps::stop();
  power::deepSleep(sleepS);
}

void setup() {
  const esp_reset_reason_t reason = esp_reset_reason();
  const bool timerWake = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
  power::earlyBoot(!timerWake);              // modem off, GPS Standby, transceiver off: first
  power::armDeadline(CYCLE_DEADLINE_S);
#if LOG_ENABLED
  Serial.begin(115200);
#endif
  stateLoadOrInit();
  traceStoreLoadOrInit();                    // before anything may shift its timestamps
  diag::boot(static_cast<int>(reason));      // diagnostic build: closes a trial cut short by a reset
  g_st.bootCount++;
#if CAR_TEST
  if (g_st.bootCount <= CAR_TEST_WAKES) s_pol = &kPolicyCarTest;
#endif

  // Abnormal resets. T-A7670 boards can brown out when the modem rail is switched on (LilyGO issue #61),
  // which the soft start prevents (power.cpp): in any case, never retry the modem on the boot that follows a
  // brown-out.
  const bool afterBrownout = reason == ESP_RST_BROWNOUT;
  const bool abnormal = afterBrownout || reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT ||
                        reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT;
  if (afterBrownout) g_st.brownouts++;
  if (abnormal) {
    g_st.abnormalResets++;
    g_st.lastAbnormalReason = static_cast<uint8_t>(reason);
    if (g_st.crashStreak < 250) g_st.crashStreak++;
  }

  // Time base: time() keeps running through deep sleep; if it went backwards, the RTC timer restarted
  // while this memory survived: rebase the stored timestamps on the new origin.
  const int64_t wakeAt = nowS();
  if (g_st.bootCount > 1 && wakeAt < g_st.lastWakeAt) {
    stateShiftTimestamps(wakeAt - g_st.lastWakeAt);
    g_st.railOffAt = 0;                      // the time since then is lost: how long the rail has been off, unknown
    g_st.clockSynced = false;
    g_st.clockAttempted = false;             // set it again at the next Wi-Fi session, not hours later
  }
  if (g_st.live) {                           // the last boot stopped short with the 4G kept up: a reset, the deadline
    g_st.live = false;
    if (g_st.liveCrashes < 250) g_st.liveCrashes++;
    g_st.liveCrashAt = wakeAt > 0 ? static_cast<uint32_t>(wakeAt) : 1u;
  } else if (g_st.liveCrashes > 0 && since(g_st.liveCrashAt, wakeAt) >= LIVE_PAUSE_S) {
    g_st.liveCrashes = 0;
  }
  // Switching the modem on (src/switch_on.h): where an abnormal reset stopped it. A report that a brown-out cut short as
  // the rail went up is tried again at the next wake, a minute from now, and not after the back-off; once
  // (docs/firmware.md).
  switchon::atBoot(abnormal, wakeAt);
  const policy::QuickRetry qr = policy::quickRetryAtBoot(abnormal, afterBrownout, switchon::atSwitchOn(g_st.resetStep),
                                                         g_st.quickRetry != 0, g_st.cellAttempt);
  s_quickRetryNow = qr.now;
  g_st.quickRetry = qr.armed ? 1 : 0;
  if (qr.cut && g_st.quickRetriesFailed < 0xFFFF) g_st.quickRetriesFailed++;
  g_st.cellAttempt = policy::kAttemptNone;

  LOGF("\n== e2008-telemetry %s | wake #%u (%s, reset %d)", FW_VERSION,
       static_cast<unsigned>(g_st.bootCount), timerWake ? "timer" : "boot", static_cast<int>(reason));
  if (s_pol != &kPolicy) LOGF("car test pace: wake every %u s, until wake #%u", CAR_TEST_SLEEP_S, CAR_TEST_WAKES);

  cycle(afterBrownout);
  for (;;) {
    power::extendDeadline(CYCLE_DEADLINE_S);
    cycle(false);
  }
}

void loop() {}
