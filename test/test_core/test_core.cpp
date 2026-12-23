// Host unit tests of the pure logic: pio test -e native
#include <unity.h>

#include <cmath>
#include <cstring>

#include "can_raw.h"
#include "diag_core.h"
#include "geo.h"
#include "policy.h"
#include "psa_can.h"
#include "rail.h"
#include "trace.h"

using policy::Bus;

static const policy::Config kCfg = {
    0.5f,              // socDeltaPct
    12 * 3600,         // heartbeatS
    3600, 1800, 600, 600,
    5.0f,              // movingKmh
    0.0f, 45.0f,       // charge temperature window
    3600, 6 * 3600,    // cellular back-off base / max
    4000, 3900,        // charge ceiling: buck off at ~80 %, allowed again below ~70 %
    3450, 1800, 600,   // low cell: no 4G below, unless charged by the car for 30 min; wakes 10 min apart
    600, 3600, 4,      // bus waking up / falling asleep without HV: 10 min apart, an hour after 4 in a row
    30,                // the car moves: a report per cycle, at least 30 s apart
};

static const policy::LiveConfig kLive = {300, 3600, 3, 15, 2, 86400};

static const policy::RescueConfig kRescue = {3500, 3800, 7200, 3 * 86400, 3, 11, 14};

void setUp() {}
void tearDown() {}

// ---------------------------------------------------------------- 0x5C3 decoding

static void test_bms_frame_captured_on_the_car() {
  const uint8_t d[8] = {0xC5, 0x00, 0x09, 0xCD, 0x00, 0x07, 0xD0, 0x00};   // seen at Ready
  const psa::BmsReading r = psa::decodeBms(d, 8);
  TEST_ASSERT_TRUE(r.socValid);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 46.1f, r.socPct);
  TEST_ASSERT_TRUE(r.packVValid);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 394.0f, r.packV);
}

static void test_bms_short_or_missing_frame_is_rejected() {
  const uint8_t d[3] = {0xC5, 0x00, 0x09};
  TEST_ASSERT_FALSE(psa::decodeBms(d, 3).socValid);
  TEST_ASSERT_FALSE(psa::decodeBms(nullptr, 8).socValid);
}

static void test_bms_not_available_soc_is_rejected() {
  const uint8_t d[8] = {0xC5, 0x00, 0x03, 0xFF, 0, 0, 0, 0};   // 0x3FF = 102.3 %
  TEST_ASSERT_FALSE(psa::decodeBms(d, 8).socValid);
}

static void test_bms_bounds() {
  const uint8_t full[8] = {0xC5, 0x00, 0x03, 0xE8, 0, 0, 0, 0};   // 1000 -> 100.0 %
  TEST_ASSERT_TRUE(psa::decodeBms(full, 8).socValid);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 100.0f, psa::decodeBms(full, 8).socPct);
  const uint8_t empty[8] = {0xC5, 0x00, 0x00, 0x00, 0, 0, 0, 0};
  TEST_ASSERT_TRUE(psa::decodeBms(empty, 8).socValid);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 0.0f, psa::decodeBms(empty, 8).socPct);
}

static void test_bms_implausible_voltage_keeps_the_soc() {
  const uint8_t d[8] = {0x00, 0x00, 0x01, 0xCD, 0, 0, 0, 0};   // 0 V, SOC 46.1 %
  const psa::BmsReading r = psa::decodeBms(d, 8);
  TEST_ASSERT_TRUE(r.socValid);
  TEST_ASSERT_FALSE(r.packVValid);
}

// ---------------------------------------------------------------- charge rule

static void test_charge_only_with_hv_up_and_temperature_ok() {
  TEST_ASSERT_FALSE(policy::chargeAllowed(Bus::Asleep, NAN, kCfg));
  TEST_ASSERT_FALSE(policy::chargeAllowed(Bus::Awake, 20.0f, kCfg));   // ignition only: no DC/DC
  TEST_ASSERT_TRUE(policy::chargeAllowed(Bus::HvUp, NAN, kCfg));       // temperature unknown
  TEST_ASSERT_TRUE(policy::chargeAllowed(Bus::HvUp, 20.0f, kCfg));
  TEST_ASSERT_FALSE(policy::chargeAllowed(Bus::HvUp, -2.0f, kCfg));
  TEST_ASSERT_FALSE(policy::chargeAllowed(Bus::HvUp, 50.0f, kCfg));
}

// ---------------------------------------------------------------- charge ceiling (80 / 70 %)

static void test_ceiling_band() {
  TEST_ASSERT_TRUE(policy::nextFilling(true, 3950, kCfg));     // filling, under 80 %: go on
  TEST_ASSERT_FALSE(policy::nextFilling(true, 4000, kCfg));    // 80 % reached
  TEST_ASSERT_FALSE(policy::nextFilling(false, 3950, kCfg));   // at the ceiling, not yet under 70 %
  TEST_ASSERT_FALSE(policy::nextFilling(false, 3900, kCfg));
  TEST_ASSERT_TRUE(policy::nextFilling(false, 3899, kCfg));    // under 70 %: fill again
  TEST_ASSERT_TRUE(policy::nextFilling(true, 0, kCfg));        // no reading: band unchanged
  TEST_ASSERT_FALSE(policy::nextFilling(false, 0, kCfg));
}

static void test_charge_needs_the_car_and_room_under_the_ceiling() {
  TEST_ASSERT_TRUE(policy::wantCharge(true, true, 3950));
  TEST_ASSERT_FALSE(policy::wantCharge(true, false, 3950));    // at its ceiling
  TEST_ASSERT_FALSE(policy::wantCharge(false, true, 3500));    // car asleep, or cabin too hot / cold
  TEST_ASSERT_TRUE(policy::wantCharge(true, false, 0));        // unreadable: the CN3065 stops at 4.2 V
  TEST_ASSERT_FALSE(policy::wantCharge(false, false, 0));
}

static void test_ceiling_over_several_wakes() {
  bool f = false;                                              // at the ceiling, discharging
  f = policy::nextFilling(f, 3880, kCfg);                      // under 70 %
  TEST_ASSERT_TRUE(policy::wantCharge(true, f, 3880));
  f = policy::nextFilling(f, 3940, kCfg);                      // car fell asleep mid-fill...
  TEST_ASSERT_FALSE(policy::wantCharge(false, f, 3940));
  f = policy::nextFilling(f, 3938, kCfg);                      // ...and woke up: the fill goes on
  TEST_ASSERT_TRUE(policy::wantCharge(true, f, 3938));
  f = policy::nextFilling(f, 4005, kCfg);                      // 80 %: buck off
  TEST_ASSERT_FALSE(policy::wantCharge(true, f, 4005));
  f = policy::nextFilling(f, 3965, kCfg);                      // voltage settling after the cut:
  TEST_ASSERT_FALSE(policy::wantCharge(true, f, 3965));        // no restart (no yo-yo every wake)
}

// ---------------------------------------------------------------- publish rule

static policy::PublishState quiet() {
  return policy::PublishState{true, false, Bus::Asleep, Bus::Asleep, false, true, 46.1f, true, 46.1f, 600, false, 0,
                              false};
}

static void test_publish_only_when_something_changed() {
  policy::PublishState s = quiet();
  TEST_ASSERT_FALSE(policy::shouldPublish(s, kCfg));
  s = quiet(); s.everPublished = false;          TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
  s = quiet(); s.pending = true;                 TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
  s = quiet(); s.locationChanged = true;         TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));   // trip unseen on CAN
  s = quiet(); s.bus = Bus::HvUp;                TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));   // woke up
  s = quiet(); s.busAtLastPublish = Bus::HvUp;   TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));   // fell asleep
  s = quiet(); s.soc = 46.5f;                    TEST_ASSERT_FALSE(policy::shouldPublish(s, kCfg));  // < 0.5 point
  s = quiet(); s.soc = 46.7f;                    TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
  s = quiet(); s.socPublishedKnown = false;      TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
  s = quiet(); s.sinceLastPublishS = 12 * 3600;  TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));   // heartbeat
}

// Car on, standing still: the module is awake and runs a cycle every minute; SOC changes go out at the 10 min pace,
// everything else at once.
static policy::PublishState driving() {
  return policy::PublishState{true, false, Bus::HvUp, Bus::HvUp, false, true, 46.1f, true, 46.1f, 60, true, 0, false};
}

static void test_publish_pace_while_the_car_is_on() {
  policy::PublishState s = driving();
  TEST_ASSERT_FALSE(policy::shouldPublish(s, kCfg));
  s = driving(); s.soc = 45.0f;                          TEST_ASSERT_FALSE(policy::shouldPublish(s, kCfg));  // 1 min after
  s = driving(); s.soc = 45.0f; s.sinceLastPublishS = 599; TEST_ASSERT_FALSE(policy::shouldPublish(s, kCfg));
  s = driving(); s.soc = 45.0f; s.sinceLastPublishS = 600; TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
  s = driving(); s.sinceLastPublishS = 3600;             TEST_ASSERT_FALSE(policy::shouldPublish(s, kCfg));  // nothing new
  s = driving(); s.locationChanged = true;               TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));   // left home
  s = driving(); s.bus = Bus::Awake;                     TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));   // switched off
  s = driving(); s.pending = true;                       TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
  s = driving(); s.socPublishedKnown = false;            TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
}

// On the road: every cycle, whether the SOC changed or not.
static void test_publish_every_cycle_while_the_car_moves() {
  policy::PublishState s = driving(); s.moved = true;      TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
  s = driving(); s.moved = true; s.sinceLastPublishS = 30; TEST_ASSERT_TRUE(policy::shouldPublish(s, kCfg));
  s = driving(); s.moved = true; s.sinceLastPublishS = 29; TEST_ASSERT_FALSE(policy::shouldPublish(s, kCfg));
  s = quiet(); s.moved = true;                             TEST_ASSERT_FALSE(policy::shouldPublish(s, kCfg));  // car off
}

// The 4G stays up from the report that shows the car on until it has stood still for a while.
static policy::Live following() { return policy::Live{true, true, true, 0, 0, 20, 600}; }

static void test_live_while_the_car_moves() {
  policy::Live l = following();                TEST_ASSERT_TRUE(policy::keepLive(l, kLive));
  l = following(); l.stillForS = 299;          TEST_ASSERT_TRUE(policy::keepLive(l, kLive));    // a long red light
  l = following(); l.stillForS = 300;          TEST_ASSERT_FALSE(policy::keepLive(l, kLive));   // waiting, charging
  l = following(); l.stillForS = 0xFFFFFFFFu;  TEST_ASSERT_FALSE(policy::keepLive(l, kLive));   // not seen to move yet
  l = following(); l.carOn = false;            TEST_ASSERT_FALSE(policy::keepLive(l, kLive));
  l = following(); l.linkUp = false;           TEST_ASSERT_FALSE(policy::keepLive(l, kLive));
  l = following(); l.fails = 2;                TEST_ASSERT_TRUE(policy::keepLive(l, kLive));
  l = following(); l.fails = 3;                TEST_ASSERT_FALSE(policy::keepLive(l, kLive));   // modem from scratch
  l = following(); l.noNetwork = 14;           TEST_ASSERT_TRUE(policy::keepLive(l, kLive));    // a dead zone
  l = following(); l.noNetwork = 15;           TEST_ASSERT_FALSE(policy::keepLive(l, kLive));
  l = following(); l.liveForS = 3600;          TEST_ASSERT_FALSE(policy::keepLive(l, kLive));   // fresh start
  l = following(); l.allowed = false;          TEST_ASSERT_FALSE(policy::keepLive(l, kLive));
}

static void test_live_is_given_up_if_it_crashes() {
  TEST_ASSERT_TRUE(policy::liveAllowed(0, 0, kLive));
  TEST_ASSERT_TRUE(policy::liveAllowed(1, 5, kLive));
  TEST_ASSERT_FALSE(policy::liveAllowed(2, 5, kLive));
  TEST_ASSERT_FALSE(policy::liveAllowed(2, 86399, kLive));
  TEST_ASSERT_TRUE(policy::liveAllowed(2, 86400, kLive));
}

static void test_link_comes_up_whenever_hv_is_up() {
  TEST_ASSERT_TRUE(policy::shouldBringLinkUp(false, Bus::HvUp, false));    // the GPS comes with the session
  TEST_ASSERT_FALSE(policy::shouldBringLinkUp(false, Bus::HvUp, true));    // GPS running: only to publish
  TEST_ASSERT_TRUE(policy::shouldBringLinkUp(true, Bus::HvUp, true));
  TEST_ASSERT_FALSE(policy::shouldBringLinkUp(false, Bus::Awake, false));
  TEST_ASSERT_TRUE(policy::shouldBringLinkUp(true, Bus::Asleep, false));
}

static void test_awake_only_while_the_car_is_on() {
  TEST_ASSERT_TRUE(policy::stayAwake(Bus::HvUp, false));
  TEST_ASSERT_FALSE(policy::stayAwake(Bus::HvUp, true));      // battery critical and not charging
  TEST_ASSERT_FALSE(policy::stayAwake(Bus::Awake, false));    // charging locked, doors...: wake cycle
  TEST_ASSERT_FALSE(policy::stayAwake(Bus::Asleep, false));
}

// ---------------------------------------------------------------- home geofence, GPS time

static void test_distance() {
  TEST_ASSERT_FLOAT_WITHIN(1.0f, 0.0f, geo::distanceM(45.0, 0.0, 45.0, 0.0));
  TEST_ASSERT_FLOAT_WITHIN(2.0f, 111195.0f, geo::distanceM(45.0, 0.0, 46.0, 0.0));      // 1 deg of latitude
  TEST_ASSERT_FLOAT_WITHIN(60.0f, 55597.0f, geo::distanceM(60.0, 0.0, 60.0, 1.0));      // 1 deg of longitude at 60 N
  TEST_ASSERT_FLOAT_WITHIN(0.5f, 111.2f, geo::distanceM(45.0, 0.0, 45.001, 0.0));       // ~111 m
  TEST_ASSERT_FLOAT_WITHIN(0.5f, geo::distanceM(45.0, 0.0, 45.002, 0.003),
                           geo::distanceM(45.002, 0.003, 45.0, 0.0));                    // symmetric
}

static void test_home_hysteresis() {
  TEST_ASSERT_TRUE(geo::nextAtHome(false, 20.0f, 150.0f, 300.0f));     // parked at home
  TEST_ASSERT_TRUE(geo::nextAtHome(false, 150.0f, 150.0f, 300.0f));
  TEST_ASSERT_FALSE(geo::nextAtHome(false, 200.0f, 150.0f, 300.0f));   // between the two: unchanged
  TEST_ASSERT_TRUE(geo::nextAtHome(true, 200.0f, 150.0f, 300.0f));
  TEST_ASSERT_TRUE(geo::nextAtHome(true, 300.0f, 150.0f, 300.0f));
  TEST_ASSERT_FALSE(geo::nextAtHome(true, 301.0f, 150.0f, 300.0f));    // left
  TEST_ASSERT_FALSE(geo::nextAtHome(true, 25000.0f, 150.0f, 300.0f));
}

static void test_gps_time() {
  TEST_ASSERT_EQUAL_INT64(0, geo::daysFromCivil(1970, 1, 1));
  TEST_ASSERT_EQUAL_INT64(11017, geo::daysFromCivil(2000, 3, 1));
  TEST_ASSERT_EQUAL_INT64(1782909296LL, geo::utcEpoch(2026, 7, 1, 12, 34, 56));
  TEST_ASSERT_EQUAL_INT64(1835481599LL, geo::utcEpoch(2028, 2, 29, 23, 59, 59));   // leap day
  TEST_ASSERT_EQUAL_INT64(-1, geo::utcEpoch(2080, 1, 6, 0, 0, 0));                 // a receiver's default date
  TEST_ASSERT_EQUAL_INT64(-1, geo::utcEpoch(2000, 1, 1, 0, 0, 0));                 // receiver default date
  TEST_ASSERT_EQUAL_INT64(-1, geo::utcEpoch(2026, 13, 1, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT64(-1, geo::utcEpoch(2026, 7, 0, 0, 0, 0));
  TEST_ASSERT_EQUAL_INT64(-1, geo::utcEpoch(2026, 7, 1, 24, 0, 0));
}

// ---------------------------------------------------------------- GPS, back-off, cadence

// Parked, one look a minute: what is on the bus is reported, but a bus that keeps waking up without the car being
// started must not empty the cell.
static policy::PublishState parked(Bus bus, Bus last, uint32_t since, uint8_t idle) {
  policy::PublishState s = quiet();
  s.bus = bus; s.busAtLastPublish = last; s.sinceLastPublishS = since; s.idleReports = idle;
  return s;
}

static void test_parked_reports_are_spaced_out() {
  TEST_ASSERT_TRUE(policy::shouldPublish(parked(Bus::Awake, Bus::Asleep, 7200, 0), kCfg));    // someone at the car
  TEST_ASSERT_FALSE(policy::shouldPublish(parked(Bus::Asleep, Bus::Awake, 60, 1), kCfg));     // asleep a minute later
  TEST_ASSERT_TRUE(policy::shouldPublish(parked(Bus::Asleep, Bus::Awake, 600, 1), kCfg));
  TEST_ASSERT_TRUE(policy::shouldPublish(parked(Bus::HvUp, Bus::Awake, 60, 200), kCfg));      // started: at once
  TEST_ASSERT_TRUE(policy::shouldPublish(parked(Bus::HvUp, Bus::Asleep, 0, 200), kCfg));
  TEST_ASSERT_TRUE(policy::shouldPublish(parked(Bus::Awake, Bus::HvUp, 60, 200), kCfg));      // switched off: at once
  TEST_ASSERT_TRUE(policy::shouldPublish(parked(Bus::Awake, Bus::Asleep, 600, 3), kCfg));
  TEST_ASSERT_FALSE(policy::shouldPublish(parked(Bus::Awake, Bus::Asleep, 600, 4), kCfg));    // again and again: hourly
  TEST_ASSERT_TRUE(policy::shouldPublish(parked(Bus::Awake, Bus::Asleep, 3600, 4), kCfg));
}

static void test_idle_report_count() {
  TEST_ASSERT_EQUAL_UINT8(1, policy::nextIdleReports(0, Bus::Awake, Bus::Asleep));
  TEST_ASSERT_EQUAL_UINT8(2, policy::nextIdleReports(1, Bus::Asleep, Bus::Awake));
  TEST_ASSERT_EQUAL_UINT8(2, policy::nextIdleReports(2, Bus::Asleep, Bus::Asleep));           // heartbeat
  TEST_ASSERT_EQUAL_UINT8(0, policy::nextIdleReports(0, Bus::Awake, Bus::HvUp));              // just parked
  TEST_ASSERT_EQUAL_UINT8(0, policy::nextIdleReports(9, Bus::HvUp, Bus::Awake));              // started
  TEST_ASSERT_EQUAL_UINT8(250, policy::nextIdleReports(250, Bus::Awake, Bus::Asleep));
}

// A day of a bus that flips at every look: the worst case stays near a report an hour.
static void test_flapping_bus_does_not_empty_the_cell() {
  policy::PublishState s = quiet();
  uint8_t idle = 0;
  uint32_t reports = 0;
  uint32_t since = 0;
  Bus last = Bus::Asleep;
  for (uint32_t minute = 0; minute < 1440; ++minute) {
    since += 60;
    s.bus = minute % 2 == 0 ? Bus::Awake : Bus::Asleep;
    s.busAtLastPublish = last; s.sinceLastPublishS = since; s.idleReports = idle;
    if (!policy::shouldPublish(s, kCfg)) continue;
    idle = policy::nextIdleReports(idle, s.bus, last);
    last = s.bus; since = 0; reports++;
  }
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(28, reports);
  TEST_ASSERT_GREATER_OR_EQUAL_UINT32(20, reports);
}

static void test_low_cell_waits_before_the_4g() {
  TEST_ASSERT_TRUE(policy::cellAllows4g(3450, false, 0, kCfg));
  TEST_ASSERT_FALSE(policy::cellAllows4g(3449, false, 0, kCfg));
  TEST_ASSERT_FALSE(policy::cellAllows4g(3400, true, 1799, kCfg));       // the car just started
  TEST_ASSERT_TRUE(policy::cellAllows4g(3400, true, 1800, kCfg));
  TEST_ASSERT_FALSE(policy::cellAllows4g(3400, false, 7200, kCfg));      // rescue charge: wait for 3.45 V
  TEST_ASSERT_TRUE(policy::cellAllows4g(0, false, 0, kCfg));             // unreadable: as before
}

// ---------------------------------------------------------------- rescue charge

static const int64_t kNoon = 20000LL * 86400 + 11 * 3600;               // 11:00 UTC

static void test_rescue_starts_at_midday_when_low_and_parked() {
  policy::Rescue r{false, 0, 0, 0};
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::Asleep, 3490, true, kNoon, kRescue));
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::Asleep, 3490, true, kNoon + 60, kRescue));
  TEST_ASSERT_TRUE(policy::rescueStep(r, Bus::Asleep, 3490, true, kNoon + 120, kRescue));     // third low reading
  TEST_ASSERT_EQUAL_UINT16(1, r.count);
  TEST_ASSERT_EQUAL_UINT32(static_cast<uint32_t>(kNoon + 120), r.startedAt);
  policy::Rescue n{false, 200, 0, 0};                                    // low for hours, but at night
  TEST_ASSERT_FALSE(policy::rescueStep(n, Bus::Asleep, 3400, true, kNoon - 60, kRescue));
  TEST_ASSERT_FALSE(policy::rescueStep(n, Bus::Asleep, 3400, true, kNoon + 3 * 3600, kRescue));
  TEST_ASSERT_TRUE(policy::rescueStep(n, Bus::Awake, 3400, true, kNoon + 86400, kRescue));    // car awake, HV down
  policy::Rescue u{false, 200, 0, 0};                                    // clock never set: any time
  TEST_ASSERT_TRUE(policy::rescueStep(u, Bus::Asleep, 3400, false, 60, kRescue));
}

static void test_rescue_needs_low_readings_in_a_row() {
  policy::Rescue r{false, 2, 0, 0};
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::Asleep, 3500, true, kNoon, kRescue));          // not below
  TEST_ASSERT_EQUAL_UINT8(0, r.lowWakes);
  r.lowWakes = 2;
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::Asleep, 0, true, kNoon, kRescue));             // unreadable
  TEST_ASSERT_EQUAL_UINT8(2, r.lowWakes);
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::HvUp, 3300, true, kNoon, kRescue));            // the car charges
  TEST_ASSERT_EQUAL_UINT8(0, r.lowWakes);
}

static void test_rescue_ends() {
  const uint32_t t0 = static_cast<uint32_t>(kNoon);
  policy::Rescue r{true, 3, 1, t0};
  TEST_ASSERT_TRUE(policy::rescueStep(r, Bus::Asleep, 3700, true, kNoon + 7199, kRescue));    // runs past 14 h
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::Asleep, 3700, true, kNoon + 7200, kRescue));   // 2 h
  r = policy::Rescue{true, 3, 1, t0};
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::Asleep, 3800, true, kNoon + 600, kRescue));    // full enough
  r = policy::Rescue{true, 3, 1, t0};
  TEST_ASSERT_TRUE(policy::rescueStep(r, Bus::Asleep, 0, true, kNoon + 600, kRescue));        // unreadable: goes on
  r = policy::Rescue{true, 3, 1, t0};
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::HvUp, 3600, true, kNoon + 600, kRescue));      // car started
  r = policy::Rescue{true, 3, 1, t0};
  TEST_ASSERT_FALSE(policy::rescueStep(r, Bus::Asleep, 3600, true, kNoon - 10, kRescue));     // clock went backwards
}

// The car's 12 V battery: a dead cell (or no 12 V at all) must not keep our buck on for good.
static void test_rescue_is_bounded_for_the_car() {
  policy::Rescue r{false, 0, 0, 0};
  uint32_t onS = 0;
  for (int64_t t = kNoon - 11 * 3600; t < kNoon + 30LL * 86400; t += 60) {
    if (policy::rescueStep(r, Bus::Asleep, 3300, true, t, kRescue)) onS += 60;                // never recovers
  }
  TEST_ASSERT_EQUAL_UINT16(10, r.count);                                 // one every 3 days over 30 days
  TEST_ASSERT_LESS_OR_EQUAL_UINT32(10 * 7200, onS);
}

static void test_cell_backoff() {
  TEST_ASSERT_TRUE(policy::cellAttemptAllowed(false, 0, 0, kCfg));
  TEST_ASSERT_FALSE(policy::cellAttemptAllowed(false, 1, 1800, kCfg));
  TEST_ASSERT_TRUE(policy::cellAttemptAllowed(false, 1, 3600, kCfg));          // 1 h
  TEST_ASSERT_FALSE(policy::cellAttemptAllowed(false, 2, 3600, kCfg));
  TEST_ASSERT_TRUE(policy::cellAttemptAllowed(false, 2, 2 * 3600, kCfg));      // 2 h
  TEST_ASSERT_FALSE(policy::cellAttemptAllowed(false, 3, 3 * 3600, kCfg));
  TEST_ASSERT_TRUE(policy::cellAttemptAllowed(false, 3, 4 * 3600, kCfg));      // 4 h
  TEST_ASSERT_FALSE(policy::cellAttemptAllowed(false, 9, 5 * 3600, kCfg));
  TEST_ASSERT_TRUE(policy::cellAttemptAllowed(false, 9, 6 * 3600, kCfg));      // capped at 6 h
  TEST_ASSERT_TRUE(policy::cellAttemptAllowed(false, 250, 6 * 3600, kCfg));
  TEST_ASSERT_TRUE(policy::cellAttemptAllowed(true, 9, 0, kCfg));              // charging: free energy
}

// A report cut short by a brown-out as the rail went up: the boot right after it does nothing, the next wake tries
// again, once. Arguments: abnormal, brownout, atSwitchOn, wasArmed, unfinished.
static void test_quick_retry_after_a_brown_out() {
  using policy::kAttemptNone;
  using policy::kAttemptNormal;
  using policy::kAttemptQuick;
  using policy::quickRetryAtBoot;
  policy::QuickRetry q = quickRetryAtBoot(true, true, true, false, kAttemptNormal);   // the boot after the brown-out
  TEST_ASSERT_FALSE(q.now);
  TEST_ASSERT_TRUE(q.armed);
  TEST_ASSERT_FALSE(q.cut);
  q = quickRetryAtBoot(false, false, false, true, kAttemptNone);                     // the next wake
  TEST_ASSERT_TRUE(q.now);
  TEST_ASSERT_FALSE(q.armed);
  TEST_ASSERT_FALSE(q.cut);
  q = quickRetryAtBoot(true, true, true, false, kAttemptQuick);                      // that retry cut short in its turn
  TEST_ASSERT_FALSE(q.now);
  TEST_ASSERT_FALSE_MESSAGE(q.armed, "the back-off goes on");
  TEST_ASSERT_TRUE(q.cut);
  q = quickRetryAtBoot(true, false, false, false, kAttemptQuick);                    // ...by a panic
  TEST_ASSERT_FALSE(q.armed);
  TEST_ASSERT_TRUE(q.cut);
  q = quickRetryAtBoot(false, false, false, false, kAttemptQuick);                   // ...by the deadline
  TEST_ASSERT_FALSE(q.armed);
  TEST_ASSERT_TRUE(q.cut);
  q = quickRetryAtBoot(true, false, true, false, kAttemptNormal);                    // a panic is no brown-out
  TEST_ASSERT_FALSE(q.now);
  TEST_ASSERT_FALSE(q.armed);
  TEST_ASSERT_FALSE(q.cut);
  q = quickRetryAtBoot(true, true, false, false, kAttemptNormal);                    // a brown-out, the rail up already
  TEST_ASSERT_FALSE_MESSAGE(q.armed, "the modem's peaks: a minute changes nothing");
  q = quickRetryAtBoot(true, true, true, false, kAttemptNone);                       // a brown-out outside any report
  TEST_ASSERT_FALSE(q.armed);
  q = quickRetryAtBoot(true, true, true, true, kAttemptNone);                        // armed, then another brown-out
  TEST_ASSERT_FALSE(q.now);
  TEST_ASSERT_FALSE(q.armed);
  q = quickRetryAtBoot(true, false, false, true, kAttemptNone);                      // armed, then a crash
  TEST_ASSERT_FALSE_MESSAGE(q.now, "never a third abnormal reset in a row");
  TEST_ASSERT_FALSE(q.armed);
}

static void test_sleep_cadence() {
  TEST_ASSERT_EQUAL_UINT32(3600, policy::nextSleepS(Bus::Asleep, false, false, false, 0, false, kCfg));
  TEST_ASSERT_EQUAL_UINT32(600, policy::nextSleepS(Bus::HvUp, true, false, false, 0, false, kCfg));    // car supplies us,
                                                                                                // buck on or at the ceiling
  TEST_ASSERT_EQUAL_UINT32(600, policy::nextSleepS(Bus::HvUp, false, true, true, 50, false, kCfg));    // driving away
  TEST_ASSERT_EQUAL_UINT32(600, policy::nextSleepS(Bus::HvUp, false, true, false, 0, false, kCfg));    // away, speed unknown
  TEST_ASSERT_EQUAL_UINT32(1800, policy::nextSleepS(Bus::HvUp, false, true, true, 0, false, kCfg));    // parked away
  TEST_ASSERT_EQUAL_UINT32(1800, policy::nextSleepS(Bus::HvUp, false, false, false, 0, false, kCfg));  // home, no charge
  TEST_ASSERT_EQUAL_UINT32(1800, policy::nextSleepS(Bus::Awake, false, false, false, 0, false, kCfg));
  TEST_ASSERT_EQUAL_UINT32(600, policy::nextSleepS(Bus::Asleep, false, false, false, 0, true, kCfg));   // cell low
  TEST_ASSERT_EQUAL_UINT32(600, policy::nextSleepS(Bus::HvUp, true, false, false, 0, true, kCfg));
}

// ---------------------------------------------------------------- GPS trace

static const trace::Config kTrace = {30, 480, 25.0f, 3.0f, 100.0f};

// Metres north of 45 N, 0 E, as a latitude.
static double north(double m) { return 45.0 + m / 111195.0; }

static void test_trace_point_when_due_and_moved() {
  trace::Buffer b;
  trace::clear(b, kTrace);
  TEST_ASSERT_TRUE(trace::add(b, 1000, north(0), 0.0, 5.0f, true, 50.0f, kTrace));     // the first: always
  TEST_ASSERT_FALSE(trace::add(b, 1029, north(300), 0.0, 5.0f, true, 50.0f, kTrace));  // too soon
  TEST_ASSERT_FALSE(trace::add(b, 1030, north(20), 0.0, 5.0f, true, 50.0f, kTrace));   // not 25 m yet
  TEST_ASSERT_TRUE(trace::add(b, 1030, north(30), 0.0, 5.0f, true, 50.0f, kTrace));
  TEST_ASSERT_FALSE(trace::add(b, 1000, north(500), 0.0, 5.0f, true, 50.0f, kTrace));  // clock went back
  TEST_ASSERT_EQUAL_UINT16(2, b.n);
  TEST_ASSERT_EQUAL_INT64(1030, b.p[1].t);
}

static void test_trace_ignores_gps_wander() {
  trace::Buffer b;
  trace::clear(b, kTrace);
  trace::add(b, 0, north(0), 0.0, 5.0f, true, 0.0f, kTrace);
  TEST_ASSERT_FALSE(trace::add(b, 60, north(60), 0.0, 5.0f, true, 1.0f, kTrace));      // stopped: wander
  TEST_ASSERT_TRUE(trace::add(b, 60, north(150), 0.0, 5.0f, true, 1.0f, kTrace));      // ...not that far
  TEST_ASSERT_FALSE(trace::add(b, 120, north(185), 0.0, 20.0f, false, 0.0f, kTrace));  // HDOP 4: 40 m needed
  TEST_ASSERT_TRUE(trace::add(b, 120, north(195), 0.0, 20.0f, false, 0.0f, kTrace));
  TEST_ASSERT_EQUAL_UINT16(3, b.n);
}

// Same steps as the ones seen on the car: standing still in a garage, then a slow street.
static void test_trace_pace_tells_a_trip_from_wander() {
  trace::Buffer b;
  trace::clear(b, kTrace);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, trace::fastestKmh(b));
  trace::add(b, 0, north(0), 0.0, 5.0f, true, 4.0f, kTrace);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, trace::fastestKmh(b));
  trace::add(b, 61, north(77), 0.0, 5.0f, true, 4.0f, kTrace);
  trace::add(b, 118, north(33), 0.0, 5.0f, true, 4.0f, kTrace);
  trace::add(b, 380, north(62), 0.0, 5.0f, true, 4.0f, kTrace);
  TEST_ASSERT_EQUAL_UINT16(4, b.n);
  TEST_ASSERT_FLOAT_WITHIN(0.2f, 4.5f, trace::fastestKmh(b));
  trace::add(b, 410, north(192), 0.0, 5.0f, true, 16.0f, kTrace);                      // 130 m in 30 s
  TEST_ASSERT_FLOAT_WITHIN(0.2f, 15.6f, trace::fastestKmh(b));
  trace::clear(b, kTrace);                                                             // sent with a report
  TEST_ASSERT_EQUAL_FLOAT(0.0f, trace::fastestKmh(b));
}

static void test_trace_full_halves_and_slows_down() {
  trace::Buffer b;
  trace::clear(b, kTrace);
  for (int i = 0; i < trace::kMaxPoints; i++) {
    TEST_ASSERT_TRUE(trace::add(b, 30 * i, north(100.0 * i), 0.0, 5.0f, true, 60.0f, kTrace));
  }
  TEST_ASSERT_EQUAL_UINT16(trace::kMaxPoints, b.n);
  TEST_ASSERT_TRUE(trace::add(b, 30 * 48, north(4800), 0.0, 5.0f, true, 60.0f, kTrace));
  TEST_ASSERT_EQUAL_UINT16(26, b.n);                    // the 24 even ones and the latest, then the new one
  TEST_ASSERT_EQUAL_UINT16(60, b.gapS);
  TEST_ASSERT_EQUAL_INT64(0, b.p[0].t);                 // the first kept
  TEST_ASSERT_EQUAL_INT64(30 * 46, b.p[23].t);
  TEST_ASSERT_EQUAL_INT64(30 * 47, b.p[24].t);          // the latest before the halving kept
  TEST_ASSERT_EQUAL_INT64(30 * 48, b.p[25].t);
  TEST_ASSERT_FALSE(trace::add(b, 30 * 48 + 59, north(9000), 0.0, 5.0f, true, 60.0f, kTrace));   // now 60 s
  for (int k = 0; k < 6; k++) trace::halve(b, kTrace);
  TEST_ASSERT_EQUAL_UINT16(480, b.gapS);                // capped
  TEST_ASSERT_EQUAL_UINT16(2, b.n);                     // the first and the latest always stay
  TEST_ASSERT_EQUAL_INT64(0, b.p[0].t);
  TEST_ASSERT_EQUAL_INT64(30 * 48, b.p[1].t);
}

static void test_trace_shift_and_garbage() {
  trace::Buffer b;
  trace::clear(b, kTrace);
  trace::add(b, 100, north(0), 0.0, 5.0f, true, 50.0f, kTrace);
  trace::add(b, 200, north(500), 0.0, 5.0f, true, 50.0f, kTrace);
  trace::shift(b, 1782909296LL);                       // the clock set from the GPS
  TEST_ASSERT_EQUAL_INT64(1782909396LL, b.p[0].t);
  TEST_ASSERT_EQUAL_INT64(1782909496LL, b.p[1].t);
  TEST_ASSERT_TRUE(trace::plausible(b, kTrace));
  trace::Buffer g = b;
  g.n = trace::kMaxPoints + 1;
  TEST_ASSERT_FALSE(trace::plausible(g, kTrace));
  g = b;
  g.gapS = 7;
  TEST_ASSERT_FALSE(trace::plausible(g, kTrace));
  g = b;
  g.p[1].lat5 = 9000001;
  TEST_ASSERT_FALSE(trace::plausible(g, kTrace));
  g = b;
  g.p[1].t = 0;                                        // out of order
  TEST_ASSERT_FALSE(trace::plausible(g, kTrace));
  trace::clear(b, kTrace);
  TEST_ASSERT_EQUAL_UINT16(0, b.n);
  TEST_ASSERT_EQUAL_UINT16(30, b.gapS);
}

static void test_trace_json() {
  char out[160];
  trace::Buffer b;
  trace::clear(b, kTrace);
  TEST_ASSERT_EQUAL_UINT32(2, trace::writeJson(out, sizeof(out), b, 1000));
  TEST_ASSERT_EQUAL_STRING("[]", out);
  b.p[0] = trace::Point{400, 4512345, -123};
  b.p[1] = trace::Point{970, -100000, 17999999};
  b.n = 2;
  const size_t n = trace::writeJson(out, sizeof(out), b, 1000);
  TEST_ASSERT_EQUAL_STRING("[[600,45.12345,-0.00123],[30,-1.00000,179.99999]]", out);
  TEST_ASSERT_EQUAL_UINT32(strlen(out), n);
  TEST_ASSERT_EQUAL_UINT32(0, trace::writeJson(out, 20, b, 1000));    // too small: nothing
  b.p[1].t = 1200;                                                     // later than now: age 0
  trace::writeJson(out, sizeof(out), b, 1000);
  TEST_ASSERT_EQUAL_STRING("[[600,45.12345,-0.00123],[0,-1.00000,179.99999]]", out);
}

// ---------------------------------------------------------------- raw CAN frames

static const uint16_t kRawIds[] = {0x552, 0x563, 0x5C1};

void test_canraw_keeps_our_ids_in_their_order() {
  canraw::Frames r;
  canraw::init(r, kRawIds, 3);
  const uint8_t a[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x42, 0x41, 0x00};
  const uint8_t b[] = {0x00, 0x80, 0xB1, 0x26, 0x00, 0xC3, 0x50, 0xFE};
  const uint8_t x[] = {0x01, 0x02};
  TEST_ASSERT_TRUE(canraw::offer(r, 0x5C1, 8, a));
  TEST_ASSERT_FALSE(canraw::offer(r, 0x123, 2, x));      // not ours
  TEST_ASSERT_FALSE(canraw::offer(r, 0x563, 0, x));      // no data
  TEST_ASSERT_TRUE(canraw::offer(r, 0x552, 8, b));
  TEST_ASSERT_EQUAL_UINT8(2, r.seen);
  TEST_ASSERT_FALSE(canraw::complete(r));
  char out[128];
  TEST_ASSERT_TRUE(canraw::writeJson(out, sizeof(out), r) > 0);
  TEST_ASSERT_EQUAL_STRING("{\"552\":\"0080B12600C350FE\",\"5C1\":\"0000000000424100\"}", out);
  const uint8_t c[] = {0x00, 0x00, 0x00, 0x00, 0x12, 0x96, 0xD0};
  TEST_ASSERT_TRUE(canraw::offer(r, 0x563, 7, c));
  TEST_ASSERT_TRUE(canraw::complete(r));
}

void test_canraw_latest_frame_but_never_a_shorter_one() {
  canraw::Frames r;
  canraw::init(r, kRawIds, 3);
  const uint8_t a[] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x42, 0x41, 0x00};
  const uint8_t b[] = {0x00, 0x00, 0x00, 0x00, 0x4B, 0x42, 0x48, 0xA1};
  TEST_ASSERT_TRUE(canraw::offer(r, 0x5C1, 8, a));
  TEST_ASSERT_FALSE(canraw::offer(r, 0x5C1, 5, b));      // shorter: kept the 8-byte one
  TEST_ASSERT_TRUE(canraw::offer(r, 0x5C1, 8, b));       // same length: the latest wins
  TEST_ASSERT_EQUAL_UINT8(1, r.seen);
  TEST_ASSERT_EQUAL_HEX8(0x48, r.data[2][6]);
  canraw::init(r, kRawIds, 3);                           // a new wake starts empty
  TEST_ASSERT_EQUAL_UINT8(0, r.seen);
}

void test_canraw_json_empty_and_no_room() {
  canraw::Frames r;
  canraw::init(r, kRawIds, 3);
  char out[64];
  TEST_ASSERT_EQUAL_UINT32(2, canraw::writeJson(out, sizeof(out), r));
  TEST_ASSERT_EQUAL_STRING("{}", out);
  const uint8_t b[] = {0x00, 0x80, 0xB1, 0x26, 0x00, 0xC3, 0x50, 0xFE};
  canraw::offer(r, 0x552, 8, b);
  TEST_ASSERT_EQUAL_UINT32(0, canraw::writeJson(out, 20, r));   // 26 characters needed
  TEST_ASSERT_EQUAL_UINT32(26, canraw::writeJson(out, 27, r));
  canraw::Frames many;
  const uint16_t ids[14] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14};
  canraw::init(many, ids, 14);                           // capped at kMaxIds
  TEST_ASSERT_EQUAL_UINT8(canraw::kMaxIds, many.nIds);
}

// ---------------------------------------------------------------- diagnostic build: trial records, schedule,
// report encoding, soft-start ramp

void test_diag_ring_wraps_and_keeps_the_latest() {
  static diagcore::Ring r;
  diagcore::ringInit(r);
  TEST_ASSERT_TRUE(diagcore::ringValid(r));
  for (int i = 0; i < diagcore::kRecs + 3; ++i) {
    diagcore::TrialRec& t = diagcore::ringOpen(r);
    t.outcome = diagcore::kOk;
    r.open = 0;
  }
  TEST_ASSERT_EQUAL_UINT8(diagcore::kRecs, r.count);
  TEST_ASSERT_EQUAL_UINT16(4, diagcore::ringAt(r, 0).seq);                     // 1 to 3 overwritten
  TEST_ASSERT_EQUAL_UINT16(diagcore::kRecs + 3, diagcore::ringAt(r, diagcore::kRecs - 1).seq);
  diagcore::TrialRec& t = diagcore::ringOpen(r);                               // a fresh record
  TEST_ASSERT_EQUAL_UINT8(diagcore::kOpen, t.outcome);
  TEST_ASSERT_EQUAL_INT8(99, t.csq);
  TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFFu, t.offS);
  TEST_ASSERT_EQUAL_UINT8(1, r.open);
  r.cur = diagcore::kRecs;                                                     // an index out of range
  TEST_ASSERT_FALSE(diagcore::ringValid(r));
  r.cur = 0;
  r.count = diagcore::kRecs + 1;
  TEST_ASSERT_FALSE(diagcore::ringValid(r));
  r.count = diagcore::kRecs;
  TEST_ASSERT_TRUE(diagcore::ringValid(r));
  TEST_ASSERT_FALSE(diagcore::ringValid(r, diagcore::kMagic ^ 1u));            // another version's ring
  r.magic = 0;                                                                 // garbage after a power loss
  TEST_ASSERT_FALSE(diagcore::ringValid(r));
  // One campaign per version: the ring's key follows FW_VERSION (FNV-1a, computed at compile time).
  static_assert(diagcore::fnv1a("a") == 0xE40C292Cu, "FNV-1a reference value");
  TEST_ASSERT_TRUE(diagcore::fnv1a("0.3.12") != diagcore::fnv1a("0.3.14"));
}

void test_diag_reset_outcomes_and_modem_cuts() {
  TEST_ASSERT_EQUAL_UINT8(diagcore::kBrownout, diagcore::outcomeForReset(diagcore::kRstBrownout));
  TEST_ASSERT_EQUAL_UINT8(diagcore::kCrash, diagcore::outcomeForReset(diagcore::kRstPanic));
  TEST_ASSERT_EQUAL_UINT8(diagcore::kCrash, diagcore::outcomeForReset(diagcore::kRstTaskWdt));
  TEST_ASSERT_EQUAL_UINT8(diagcore::kDeadline, diagcore::outcomeForReset(diagcore::kRstDeepSleep));
  TEST_ASSERT_EQUAL_UINT8(diagcore::kRestart, diagcore::outcomeForReset(diagcore::kRstSw));
  TEST_ASSERT_EQUAL_UINT8(diagcore::kReset, diagcore::outcomeForReset(1));     // power-on
  TEST_ASSERT_TRUE(diagcore::abnormalReset(diagcore::kRstBrownout));
  TEST_ASSERT_FALSE(diagcore::abnormalReset(diagcore::kRstDeepSleep));
  TEST_ASSERT_FALSE(diagcore::modemStarted(diagcore::kRailOn));               // modem never started
  TEST_ASSERT_FALSE(diagcore::modemStarted(diagcore::kRailSettle));
  TEST_ASSERT_TRUE(diagcore::modemStarted(diagcore::kPwrkey));
  TEST_ASSERT_TRUE(diagcore::modemStarted(diagcore::kPowerOff));              // still shutting down
  TEST_ASSERT_FALSE(diagcore::modemStarted(diagcore::kRailOff));
  TEST_ASSERT_FALSE(diagcore::modemStarted(diagcore::kGpsSearch));                  // position search: modem off
}

// What happens after a reset cut a trial short: an expected trip at a raised threshold sleeps first, a real
// failure gets one retry at once, a failed retry sleeps first; only a cut of the running modem counts.
void test_diag_close_on_reset() {
  static diagcore::Ring r;
  diagcore::ringInit(r);
  auto open = [&](uint8_t variant, uint8_t level, uint8_t step) {
    diagcore::TrialRec& t = diagcore::ringOpen(r);
    t.variant = variant;
    t.bodLevel = level;
    t.step = step;
    r.retryDue = 0;
    r.sleepFirst = 0;
    return &t;
  };
  diagcore::TrialRec* t = open(diagcore::kBase, 7, diagcore::kRailOn);        // the margin measured
  diagcore::closeOnReset(r, diagcore::kRstBrownout);
  TEST_ASSERT_EQUAL_UINT8(diagcore::kBrownout, t->outcome);
  TEST_ASSERT_EQUAL_UINT8(0, r.open);
  TEST_ASSERT_EQUAL_UINT8(1, r.sleepFirst);
  TEST_ASSERT_EQUAL_UINT8(0, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(0, r.modemCuts);
  t = open(diagcore::kBuck, 3, diagcore::kRailOn);                            // buck: hand-back included
  diagcore::closeOnReset(r, diagcore::kRstBrownout);
  TEST_ASSERT_EQUAL_UINT8(1, r.sleepFirst);
  t = open(diagcore::kBase, 0, diagcore::kRailOn);                            // production level: a failure
  diagcore::closeOnReset(r, diagcore::kRstBrownout);
  TEST_ASSERT_EQUAL_UINT8(1, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(0, r.sleepFirst);
  TEST_ASSERT_EQUAL_UINT8(0, r.modemCuts);
  t = open(diagcore::kRetry, 0, diagcore::kRailOn);                           // the retry fails too
  diagcore::closeOnReset(r, diagcore::kRstBrownout);
  TEST_ASSERT_EQUAL_UINT8(1, r.sleepFirst);
  TEST_ASSERT_EQUAL_UINT8(0, r.retryDue);
  t = open(diagcore::kBase, 7, diagcore::kRegister);                          // raised level, but later on:
  diagcore::closeOnReset(r, diagcore::kRstBrownout);                          // a real cut of the modem
  TEST_ASSERT_EQUAL_UINT8(1, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(1, r.modemCuts);
  t = open(diagcore::kBase, 0, diagcore::kHttps);                             // a crash with the modem on
  diagcore::closeOnReset(r, diagcore::kRstPanic);
  TEST_ASSERT_EQUAL_UINT8(diagcore::kCrash, t->outcome);
  TEST_ASSERT_EQUAL_UINT8(1, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(2, r.modemCuts);
  t = open(diagcore::kBase, 0, diagcore::kPdp);                               // the deadline's sleep: no retry
  diagcore::closeOnReset(r, diagcore::kRstDeepSleep);
  TEST_ASSERT_EQUAL_UINT8(diagcore::kDeadline, t->outcome);
  TEST_ASSERT_EQUAL_UINT8(0, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(0, r.sleepFirst);
  TEST_ASSERT_EQUAL_UINT8(2, r.modemCuts);
  t = open(diagcore::kAway, 0, diagcore::kRailOn);                             // the away cycle cut at its
  diagcore::closeOnReset(r, diagcore::kRstBrownout);                          // switch-on: a failure,
  TEST_ASSERT_EQUAL_UINT8(diagcore::kBrownout, t->outcome);                   // retried at once
  TEST_ASSERT_EQUAL_UINT8(1, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(0, r.sleepFirst);
  TEST_ASSERT_EQUAL_UINT8(2, r.modemCuts);
  t = open(diagcore::kRamp, 0, diagcore::kRailOn);                             // a soft start that still browns
  diagcore::closeOnReset(r, diagcore::kRstBrownout);                          // out: retried at once
  TEST_ASSERT_EQUAL_UINT8(1, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(0, r.sleepFirst);
  t = open(diagcore::kPulses, 0, diagcore::kRailOn);
  diagcore::closeOnReset(r, diagcore::kRstBrownout);
  TEST_ASSERT_EQUAL_UINT8(1, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(2, r.modemCuts);
  t = open(diagcore::kAway, 0, diagcore::kGpsSearch);                                // cut in the position search:
  diagcore::closeOnReset(r, diagcore::kRstBrownout);                          // the modem was still off
  TEST_ASSERT_EQUAL_UINT8(1, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(2, r.modemCuts);
  r.open = 0;                                                                  // nothing open: nothing changes
  r.retryDue = 0;
  diagcore::closeOnReset(r, diagcore::kRstBrownout);
  TEST_ASSERT_EQUAL_UINT8(0, r.retryDue);
  TEST_ASSERT_EQUAL_UINT8(0, r.sleepFirst);
}

// Every trial after 10 min off, where the plain switch-on browned out every time.
void test_diag_schedule_repeats() {
  TEST_ASSERT_EQUAL_UINT8(1, diagcore::kScheduleLen);                          // the pulses alone
  for (uint16_t i = 0; i < 256; ++i) {                                         // schedIdx wraps cleanly
    const diagcore::Slot& s = diagcore::slotAt(static_cast<uint8_t>(i));
    TEST_ASSERT_EQUAL_UINT16(600, s.offS);                                     // every 10 min
    TEST_ASSERT_EQUAL_UINT8(diagcore::kPulses, s.variant);
    TEST_ASSERT_EQUAL_UINT8(0, s.bodLevel);                                     // the production threshold
  }
  TEST_ASSERT_TRUE(diagcore::awayCycle(diagcore::kPulses));                     // GPS window first
  TEST_ASSERT_TRUE(diagcore::awayCycle(diagcore::kRamp));
  TEST_ASSERT_FALSE(diagcore::awayCycle(diagcore::kRetry));
  TEST_ASSERT_FALSE(diagcore::awayCycle(diagcore::kBase));
}

// Variant kRamp: 400 us down to 5 us over 200 ms, one RMT item per pulse.
void test_diag_ramp() {
  diagcore::Ramp g = diagcore::rampInit(400.0f, 5.0f, 200000.0f);
  float p = 0.0f, first = 0.0f, last = 0.0f, prev = 1e9f;
  double sum = 0.0;
  int n = 0;
  bool shrinking = true;
  while (diagcore::rampNext(g, p)) {
    if (n == 0) first = p;
    if (p >= prev) shrinking = false;
    prev = p;
    last = p;
    sum += p;
    ++n;
  }
  TEST_ASSERT_TRUE(shrinking);
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 400.0f, first);
  TEST_ASSERT_TRUE(last >= 5.0f && last < 5.1f);
  TEST_ASSERT_TRUE(n > 2100 && n < 2300);                                     // ~2200 pulses
  TEST_ASSERT_TRUE(sum > 195000.0 && sum < 201000.0);                         // ~200 ms
  TEST_ASSERT_FALSE(diagcore::rampNext(g, p));                                // over, and stays over
  // The period shrinks linearly with time
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 400.0f, diagcore::rampPeriodAt(400.0f, 5.0f, 200000.0f, 0.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 202.5f, diagcore::rampPeriodAt(400.0f, 5.0f, 200000.0f, 100000.0f));
  TEST_ASSERT_FLOAT_WITHIN(0.01f, 5.0f, diagcore::rampPeriodAt(400.0f, 5.0f, 200000.0f, 250000.0f));
  // RMT items: 1 tick high (12.5 ns), the rest low, within 15 bits
  TEST_ASSERT_EQUAL_UINT16(31999, diagcore::rampLowTicks(400.0f));
  TEST_ASSERT_EQUAL_UINT16(399, diagcore::rampLowTicks(5.0f));
  TEST_ASSERT_EQUAL_UINT16(32767, diagcore::rampLowTicks(1000.0f));
  TEST_ASSERT_EQUAL_UINT16(1, diagcore::rampLowTicks(0.0f));
  // Degenerate settings never loop forever
  diagcore::Ramp bad = diagcore::rampInit(5.0f, 400.0f, 200000.0f);
  int m = 0;
  while (diagcore::rampNext(bad, p) && m < 100000) ++m;
  TEST_ASSERT_TRUE(m < 100000);
  // Breadcrumbs in tenths of a ms, short of the markers
  TEST_ASSERT_EQUAL_UINT16(0, diagcore::rampProgDs(-5));
  TEST_ASSERT_EQUAL_UINT16(953, diagcore::rampProgDs(95321));
  TEST_ASSERT_EQUAL_UINT16(diagcore::kRampTimeout - 1, diagcore::rampProgDs(10000000000LL));
}

void test_diag_report_encoding() {
  static diagcore::Ring r;
  diagcore::ringInit(r);
  char out[2048];
  const size_t empty = diagcore::encode(r, 16, out, sizeof(out), 16);
  TEST_ASSERT_EQUAL_STRING("\"dg\":{\"v\":3,\"done\":0,\"cuts\":0,\"left\":16,\"r\":[]}", out);
  TEST_ASSERT_EQUAL_UINT32(strlen(out), empty);
  diagcore::TrialRec& t = diagcore::ringOpen(r);
  t.variant = diagcore::kSleep;
  t.bodLevel = 0;
  t.offS = 3605;
  t.at = 1798000000u;
  t.step = diagcore::kRailOn;
  t.reached = diagcore::kRailOn;
  t.outcome = diagcore::kBrownout;
  t.vIdle = 4012;
  t.vRailMin = 3871;
  t.railMinUs = 140;
  t.railSamples = 2900;
  t.rampProg = 953;                                                            // cut 95.3 ms into the ramp,
  t.vRampMin = 3990;                                                           // its lowest at 90.1 ms
  t.rampMinProg = 901;
  r.open = 0;
  r.trialsDone = 1;
  diagcore::TrialRec& u = diagcore::ringOpen(r);                               // unknown off time
  u.variant = diagcore::kRetry;
  u.outcome = diagcore::kOk;
  u.csq = 21;
  u.http = 200;
  u.upDs = 187;
  u.cbcMv = 3921;
  u.vGps = 4031;
  u.gpsDs = -600;                                                              // no fix in 60 s
  r.open = 0;
  r.trialsDone = 2;
  const size_t n = diagcore::encode(r, 14, out, sizeof(out), 16);
  TEST_ASSERT_EQUAL_STRING(
      "\"dg\":{\"v\":3,\"done\":2,\"cuts\":0,\"left\":14,\"r\":["
      "[1,2,0,3605,2,2,3,99,4012,3871,140,2900,0,0,0,0,0,0,0,0,0,0,0,953,3990,901,0,1798000000],"
      "[2,1,0,-1,0,0,1,21,0,0,0,0,0,0,0,0,0,0,3921,200,187,4031,-600,0,0,0,0,0]]}",
      out);
  TEST_ASSERT_EQUAL_UINT32(strlen(out), n);
  TEST_ASSERT_EQUAL_UINT32(1, diagcore::encode(r, 14, out, sizeof(out), 1) > 0);   // latest only
  TEST_ASSERT_NOT_NULL(strstr(out, "[2,1,0,-1,"));
  TEST_ASSERT_NULL(strstr(out, "[1,2,0,"));
  TEST_ASSERT_EQUAL_UINT32(0, diagcore::encode(r, 14, out, 60, 16));          // no room: nothing
  TEST_ASSERT_EQUAL_STRING("", out);
  for (int i = 0; i < diagcore::kRecs; ++i) {                                  // worst case fits the buffer
    diagcore::TrialRec& w = diagcore::ringOpen(r);
    w.offS = 0x7FFFFFFFu; w.at = 0xFFFFFFFFu; w.csq = -128; w.http = -32768;
    w.vIdle = w.vRailMin = w.railMinUs = w.railSamples = w.vSwitchMin = 65535;
    w.vSettle = w.vBoot = w.vReg = w.vPdp = w.vHttps = w.cbcMv = w.upDs = w.vGps = 65535;
    w.gpsDs = -32768;
    w.rampProg = w.vRampMin = w.rampMinProg = w.rampEnd = 65535;
    w.seq = 65535; w.variant = w.bodLevel = w.step = w.reached = w.outcome = 255;
    r.open = 0;
  }
  r.trialsDone = 255;
  r.modemCuts = 255;
  static char big[diagcore::kHeaderMaxChars + diagcore::kReportRecs * diagcore::kRecMaxChars + 1];
  const size_t worst = diagcore::encode(r, 255, big, sizeof(big), diagcore::kReportRecs);
  TEST_ASSERT_TRUE(worst > 0);
  TEST_ASSERT_TRUE(worst <= diagcore::kHeaderMaxChars + diagcore::kReportRecs * diagcore::kRecMaxChars);
  // Short of room: the latest records that fit, not nothing
  const size_t some = diagcore::encodeFit(r, 255, big, 600, diagcore::kReportRecs);
  TEST_ASSERT_TRUE(some > 0 && some < 600);
  TEST_ASSERT_EQUAL_UINT32(some, strlen(big));
  TEST_ASSERT_EQUAL_STRING("]}", big + some - 2);
  TEST_ASSERT_EQUAL_UINT32(0, diagcore::encodeFit(r, 255, big, 20, diagcore::kReportRecs));
}

void test_diag_cbc_parsing() {
  TEST_ASSERT_EQUAL_UINT16(3749, diagcore::parseCbcMv("\r\n+CBC: 3.749V\r\n\r\nOK\r\n"));
  TEST_ASSERT_EQUAL_UINT16(3900, diagcore::parseCbcMv("+CBC: 3.9V"));
  TEST_ASSERT_EQUAL_UINT16(4012, diagcore::parseCbcMv("+CBC:4.0123V"));          // three decimals kept
  TEST_ASSERT_EQUAL_UINT16(0, diagcore::parseCbcMv("ERROR"));
  TEST_ASSERT_EQUAL_UINT16(0, diagcore::parseCbcMv("+CBC: V"));
  TEST_ASSERT_EQUAL_UINT16(0, diagcore::parseCbcMv("+CBC: 0,95,3800"));          // other modems' format
  TEST_ASSERT_EQUAL_UINT16(0, diagcore::parseCbcMv(nullptr));
  TEST_ASSERT_EQUAL_UINT16(0, diagcore::parseCbcMv("+CB"));
}

// ---------------------------------------------------------------- modem rail soft start

// The sequence validated on the board (37 switch-ons out of 37 after 10 min off on the 18650 alone, where the
// plain edge browned out 11 times out of 11): any change needs new trials.
static void test_rail_soft_start_is_the_validated_sequence() {
  const uint8_t validated[] = {2, 5, 10, 20, 20};
  TEST_ASSERT_EQUAL_UINT8(sizeof(validated), rail::kPulses);
  TEST_ASSERT_EQUAL_UINT8_ARRAY(validated, rail::kPulseUs, sizeof(validated));
  TEST_ASSERT_EQUAL_UINT32(60, rail::kGapMs);
  TEST_ASSERT_TRUE(rail::kPulses * rail::kGapMs <= 400);   // ~0.3 s before the edge
}

int main(int, char**) {
  UNITY_BEGIN();
  RUN_TEST(test_bms_frame_captured_on_the_car);
  RUN_TEST(test_bms_short_or_missing_frame_is_rejected);
  RUN_TEST(test_bms_not_available_soc_is_rejected);
  RUN_TEST(test_bms_bounds);
  RUN_TEST(test_bms_implausible_voltage_keeps_the_soc);
  RUN_TEST(test_charge_only_with_hv_up_and_temperature_ok);
  RUN_TEST(test_ceiling_band);
  RUN_TEST(test_charge_needs_the_car_and_room_under_the_ceiling);
  RUN_TEST(test_ceiling_over_several_wakes);
  RUN_TEST(test_publish_only_when_something_changed);
  RUN_TEST(test_publish_pace_while_the_car_is_on);
  RUN_TEST(test_publish_every_cycle_while_the_car_moves);
  RUN_TEST(test_live_while_the_car_moves);
  RUN_TEST(test_live_is_given_up_if_it_crashes);
  RUN_TEST(test_link_comes_up_whenever_hv_is_up);
  RUN_TEST(test_awake_only_while_the_car_is_on);
  RUN_TEST(test_distance);
  RUN_TEST(test_home_hysteresis);
  RUN_TEST(test_gps_time);
  RUN_TEST(test_parked_reports_are_spaced_out);
  RUN_TEST(test_idle_report_count);
  RUN_TEST(test_flapping_bus_does_not_empty_the_cell);
  RUN_TEST(test_low_cell_waits_before_the_4g);
  RUN_TEST(test_rescue_starts_at_midday_when_low_and_parked);
  RUN_TEST(test_rescue_needs_low_readings_in_a_row);
  RUN_TEST(test_rescue_ends);
  RUN_TEST(test_rescue_is_bounded_for_the_car);
  RUN_TEST(test_cell_backoff);
  RUN_TEST(test_quick_retry_after_a_brown_out);
  RUN_TEST(test_sleep_cadence);
  RUN_TEST(test_trace_point_when_due_and_moved);
  RUN_TEST(test_trace_ignores_gps_wander);
  RUN_TEST(test_trace_pace_tells_a_trip_from_wander);
  RUN_TEST(test_trace_full_halves_and_slows_down);
  RUN_TEST(test_trace_shift_and_garbage);
  RUN_TEST(test_trace_json);
  RUN_TEST(test_canraw_keeps_our_ids_in_their_order);
  RUN_TEST(test_canraw_latest_frame_but_never_a_shorter_one);
  RUN_TEST(test_canraw_json_empty_and_no_room);
  RUN_TEST(test_diag_ring_wraps_and_keeps_the_latest);
  RUN_TEST(test_diag_reset_outcomes_and_modem_cuts);
  RUN_TEST(test_diag_close_on_reset);
  RUN_TEST(test_diag_schedule_repeats);
  RUN_TEST(test_diag_ramp);
  RUN_TEST(test_diag_report_encoding);
  RUN_TEST(test_diag_cbc_parsing);
  RUN_TEST(test_rail_soft_start_is_the_validated_sequence);
  return UNITY_END();
}
