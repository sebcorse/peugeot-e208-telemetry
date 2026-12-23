// Settings: policy choices, not hardware facts (those are in board.h). The values that belong to your own
// installation (APN, server addresses, home position) are in secrets.h.
#pragma once

#ifndef FW_VERSION                          // tools/ota_publish.sh can set another one for a test build
#define FW_VERSION              "0.3.19"
#endif
#define PAYLOAD_SCHEMA          1

#ifndef LOG_ENABLED
#define LOG_ENABLED             1       // serial logs at 115200 (a few ms per wake)
#endif

// ---- Wake cadence, seconds. Parked: one wake a minute, listen to the CAN bus, back to sleep if it is silent.
// Traffic on the bus, or HEARTBEAT_S without a report: GPS + 4G. A silent wake costs ~0.012 mAh, 17 mAh a day:
// about 45 days on the 18650 alone with the rail's top-ups (RAIL_TOPUP), 55 without (docs/firmware.md, "Autonomy").
// While the car is on (HV up) the module does not sleep between two cycles: see DRIVE_WAIT_S and LIVE_PERIOD_S.
// SLEEP_MOVING_S is then the pace of the reports that only carry a new SOC, the car standing still or charging
// (policy::shouldPublish).
#if defined(BENCH_FAST) && BENCH_FAST
#define SLEEP_MOVING_S          60
#define SLEEP_STILL_S           60
#define SLEEP_ASLEEP_S          60
#define SLEEP_CHARGING_S        60
#else
#define SLEEP_MOVING_S          (10 * 60)
#define SLEEP_STILL_S           60          // car awake, HV down
#define SLEEP_ASLEEP_S          60
#define SLEEP_CHARGING_S        (10 * 60)  // our buck is on: energy is free, and this bounds how long
                                           // it stays on after the car has gone to sleep
#endif
#define SLEEP_LOOK_AGAIN_S      1          // after a report with the car awake, HV down: started meanwhile?
#define SLEEP_LOW_S             (10 * 60)  // 18650 below BAT_LOW_MV, nothing charging it
#define SLEEP_AFTER_DEADLINE_S  (30 * 60)  // after a wake cycle that overran CYCLE_DEADLINE_S
#define MOVING_KMH              5.0f

// ---- Car on: the car supplies us. With HV up the module stays awake between cycles: CPU at 80 MHz, CAN
// listened to, GPS running and its latest fix kept. It starts a new cycle after DRIVE_WAIT_S, at once when
// home/away changes, or when the car switches off (DRIVE_OFF_SNIFFS listens in a row without 0x5C3: one missed
// frame is not that). Each cycle still begins with a 1 s deep sleep hop, which cuts the GPS supply (IO12 is a
// strapping pin, never held high through a reset): the receiver restarts, 7-16 s to a fix when parked, longer
// on the road. That is for a receiver that knows its satellites. After hours without them it needs their data again:
// 30 s of each, heard without a break, so minutes with a weak signal. No hop then, nor 4G off, until its first
// position, for GPS_SEARCH_MAX_S in a row at most (then a hop, and the 4G is no longer kept up for it).
#define DRIVE_WAIT_S            60
#define DRIVE_OFF_SNIFFS        2
#define GPS_SEARCH_MAX_S        (20 * 60)
#define GPS_SEARCH_LIVE_S       60          // past this, a search is live mode: a reset then counts (LIVE_CRASHES_MAX)

// ---- Live: while the car moves, a report a minute. The 4G session stays up in between and the cycles follow one
// another without the 1 s hop above: one modem switch-on per trip, and the GPS never stops. Rules: policy::keepLive.
// About 6 KB per report, 0.4 MB per hour on the road. If this ever makes the box crash LIVE_CRASHES_MAX times, it goes
// back by itself for a day to a 4G session per report, every SLEEP_MOVING_S.
#ifndef LIVE_ENABLED
#define LIVE_ENABLED            (!CAR_TEST && !DIAG_LTE)
#endif
#define LIVE_PERIOD_S           60          // from the start of a cycle to the next
#define LIVE_WAIT_MIN_S         35          // ...later if the report took long: two trace points tell a moving car
#define LIVE_GAP_S              30          // never two reports closer than this because the car moved
#define LIVE_MIN_KMH            10.0f       // moving: this fast between two trace points (trace::fastestKmh)
#define LIVE_STILL_S            (5 * 60)    // standing still for this long (from the GPS's first position): 4G off
#define LIVE_MAX_S              (60 * 60)   // then a fresh start: 1 s of deep sleep, the modem from scratch
#define LIVE_FAILS_MAX          3           // reports in a row that failed, registered on the network: same
#define LIVE_NO_NETWORK_MAX     15          // without network, a dead zone: same, but the modem is left to look for it
#define LIVE_MIN_HEAP           (100 * 1024)   // free memory, bytes: same (the usual figure is over 200 KB)
#define LIVE_CRASHES_MAX        2
#define LIVE_PAUSE_S            (24 * 3600)

// ---- Car test build (env t-a7670g-cartest): one-minute cycles, publishes at least every 3 min (every minute
// while HV is up), for the first CAR_TEST_WAKES wakes after a clean start, then the normal pace above by itself:
// a module left in test mode does not drain its battery for good.
#ifndef CAR_TEST
#define CAR_TEST                0
#endif
// No sleep during the tests: between cycles the module stays awake listening to the CAN (CPU at 80 MHz) and
// starts a cycle at once when the car wakes up, then hops through a 1 s deep sleep so that every cycle starts as
// a timer wake. Below CAR_TEST_AWAKE_MIN_MV (car not supplying) it sleeps.
#define CAR_TEST_SLEEP_S        60
#define CAR_TEST_HEARTBEAT_S    180
#define CAR_TEST_WAKES          10080   // ~7 days of one-minute cycles, then the normal pace
#define CAR_TEST_AWAKE_MIN_MV   3600

// ---- Publish only when something changed, plus a heartbeat so that a dead module shows.
#define SOC_DELTA_PCT           0.5f
#if defined(BENCH_FAST) && BENCH_FAST
#define HEARTBEAT_S             180     // bench: a publish, so a read of the OTA manifest, every 3 min
#else
#define HEARTBEAT_S             (6 * 3600)  // position included
#endif
// A bus that wakes up and falls asleep again and again without the HV: at one look a minute, a report each
// time would empty the 18650 in days. At least 10 min apart, then an hour after 4 in a row. The HV going up or
// down, leaving home and coming back are published at once.
#define IDLE_GAP_S              (10 * 60)
#define IDLE_GAP_LONG_S         (60 * 60)
#define IDLE_REPORTS_FAST       4

// ---- CAN (TWAI listen-only, 500 kbit/s). The transceiver's D pin is not wired to the ESP32.
#define CAN_PROBE_MS            300     // no frame at all within this window = bus asleep
#define CAN_WINDOW_MS           2000    // max listening time to catch 0x5C3 (+ cabin temperature)
#define CABIN_TEMP_CAN_ID       0x000   // TODO: frame not identified yet (0 = none)

// ---- Raw frames for study. Each wake with the HV up listens until it holds one frame of each
// (CAN_RAW_WINDOW_MS at most), and the report carries them as they are: "can": {"552": "0080B12600C350FE",
// ...}. Home Assistant works out the odometer (0x552), the SOH (0x563 with the SOC), the 12 V (0x44E), the outside
// temperature (0x5B2) and the battery's (0x3F4); the others are kept for study. See docs/can-frames.md. Most of them
// come about once a second: 3 s catches them.
#define CAN_RAW_IDS             {0x552, 0x563, 0x5C1, 0x583, 0x3F4, 0x3A8, 0x5B2, 0x3CE, 0x44E}
#define CAN_RAW_WINDOW_MS       3000

// ---- Charge window on cabin temperature (only once CABIN_TEMP_CAN_ID is known)
#define CHARGE_TEMP_MIN_C       0.0f    // Li-ion: never charge below 0 degC
#define CHARGE_TEMP_MAX_C       45.0f

// ---- Module battery (18650), millivolts. 0 = ADC failure: treated as unknown, not as empty.
// At rest, a Samsung 35E keeps about 18 % at 3.45 V, 24 % at 3.50 V (lygte-info's 0.2 A curve).
#define BAT_LOW_MV              3450    // below: no 4G, no GPS, a wake every SLEEP_LOW_S...
#define BAT_LOW_CHARGE_S        (30 * 60)   // ...unless the car has been charging us for this long
#define BAT_CRITICAL_MV         3300    // below: CAN probe only (so charging can still start)

// ---- Charge ceiling. The CN3065 always fills the 18650 to 4.2 V (100 %) and has no setting: our buck is held
// off from BAT_CHARGE_STOP_MV up, and allowed again below BAT_CHARGE_START_MV, so that the cell never sits full
// in a hot car. At rest, 35E/MJ1-type cells: 4.00 V ~ 80 %, 3.90 V ~ 70 %. The 10-point gap also covers the
// voltage settling back by itself once the charge stops.
#define BAT_CHARGE_STOP_MV      4000    // ~80 %: buck off
#define BAT_CHARGE_START_MV     3900    // ~70 %: buck allowed again (while the car supplies us)
#define BAT_REST_MS             1000    // buck cut at least this long before the reading: under charge
                                        // the cell reads tens of mV high, several points near 80 %
#define BAT_ADC_CAL_PERMIL      0       // reading correction, per mille, from a multimeter on the cell:
                                        // (multimeter / reading - 1) x 1000. 0 = not calibrated.

// ---- Rescue charge. Car parked, cell low: our buck on from the car's 12 V, always present at the OBD port,
// although the car is asleep. An empty cell would be the end: the buck's EN is off by default, only a running
// ESP32 raises it. About 1000 mAh each time, 27 days parked, for ~0.45 Ah from the car's 12 V battery. Starts
// between 11 and 14 h UTC (around midday in Europe, the warmest hours; adapt to your longitude): the cabin
// temperature is unknown while the car sleeps, and Li-ion must not be charged below 0 degC.
#define RESCUE_START_MV         3500
#define RESCUE_STOP_MV          3800
#define RESCUE_MAX_S            (2 * 3600)
#define RESCUE_MIN_GAP_S        (3 * 24 * 3600)
#define RESCUE_LOW_WAKES        3
#define RESCUE_FROM_HOUR_UTC    11
#define RESCUE_TO_HOUR_UTC      14
// Before each report with the car asleep: buck on for this long, the rise of the cell goes out as
// "chg_test_mv". A few tens of mV: the car's 12 V is there and the rescue charge would work.
#define CHARGE_TEST_MS          3000

// ---- Wi-Fi: off by default (in a car, the home Wi-Fi is often too weak at the parking spot). Home/away then
// comes from the GPS (HOME_* below), the clock from the GPS, every report and update goes over 4G. 1 brings back
// the home SSID scan at every wake, MQTT at home, NTP and the update over Wi-Fi.
#ifndef WIFI_ENABLED
#define WIFI_ENABLED            0
#endif
// "At home" = home SSID seen by a directed scan, at every wake (~0.3 s of radio)
#define WIFI_SCAN_MS_PER_CHAN   120
#define WIFI_CONNECT_TIMEOUT_MS 6000
#define CLOCK_SYNC_EVERY_S      (24 * 3600)
#define CLOCK_RETRY_S           (6 * 3600)  // NTP unreachable: do not retry at every wake
#define NTP_TIMEOUT_MS          7000        // lwIP delays the first SNTP request by 0-5 s at random

// ---- MQTT, home broker (WIFI_ENABLED only). The broker must let the box write tele/# and read #.
#define MQTT_TOPIC_STATE        "tele/e2008/state"
#define MQTT_CLIENT_ID          "e2008-telemetry"
#define MQTT_ECHO_TIMEOUT_MS    1500        // delivery check: wait for our retained message back

// ---- Firmware update over Wi-Fi at home (src/ota.h), WIFI_ENABLED only. The broker must refuse writes on cmd/#
// to everything but the publisher (tools/ota_publish.sh), or anything on that network could offer an image. The
// image comes from OTA_URL_PREFIX (secrets.h) only.
#define MQTT_TOPIC_OTA          "cmd/e2008/ota"
#define OTA_MANIFEST_WAIT_MS    800         // retained manifest, read after each publish at home
#define OTA_HTTP_TIMEOUT_MS     10000
#define OTA_MIN_BATTERY_MV      3600        // no update below (a cut mid-way is harmless, but pointless)
#define OTA_MAX_TRIES           3           // per version, then it is skipped until a newer one
// Update over LTE, the only way in without Wi-Fi. Read after every report sent over 4G. Secret prefix in
// secrets.h (OTA_LTE_URL_PREFIX).
#ifndef BENCH_FORCE_LTE                     // bench only: skip the Wi-Fi, to test the 4G path at home
#define BENCH_FORCE_LTE         0
#endif
#ifndef OTA_LTE
#define OTA_LTE                 1
#endif
#define OTA_LTE_CHUNK           65536       // bytes per HTTPS range request (the modem caches each answer)
#define OTA_LTE_TIME_S          600         // cycle deadline re-armed for the download through the modem
#define OTA_LTE_RESERVE_S       240         // kept at its end, no new request then: last answer + clean shutdown
#define OTA_RETRY_WAIT_MS       5000        // a piece that did not come: pause before asking for it again
#define OTA_MODEM_BUSY_MS       15000       // ...and the modem may still be closing the failed request: deaf this long
#define OTA_PIECE_TRIES         5           // requests in a row without one more byte: given up until the next report
#define OTA_LIVE_GAP_S          (10 * 60)   // 4G kept up while the car moves: the manifest is read this often only
#ifndef OTA_TEST_NEVER_CONFIRM
#define OTA_TEST_NEVER_CONFIRM  0           // 1 only in env ota-rollback-test: checks the return to the old one
#endif

// ---- Cellular (LTE Cat-1). The APN is in secrets.h.
#define CELL_LTE_ONLY           1       // the A7670G also does GSM: do not waste time searching for it
#define CELL_BOOT_TIMEOUT_MS    35000   // PWRKEY, up to 15 s of silence, PWRKEY again, 15 s more
#define CELL_SIM_TIMEOUT_MS     10000
#define CELL_REG_TIMEOUT_MS     90000
#define CELL_NETOPEN_WAIT_MS    15000   // the fork only waits 1 s for "+NETOPEN: 0"
#define CELL_RESUME_REG_MS      10000   // session kept up, registration lost (dead zone): wait this long for it
#define CELL_SESSION_BUDGET_MS  150000  // power-on to PDP; also capped by the cycle deadline
#define CELL_RESERVE_S          150     // kept before the deadline for HTTPS + clean shutdown
#define CELL_BACKOFF_BASE_S     (60 * 60)   // no coverage: retry after 1 h, 2 h, 4 h, then every 6 h
#define CELL_BACKOFF_MAX_S      (6 * 3600)

// ---- Home, without Wi-Fi: the GPS fix within HOME_ENTER_M of the home point (HOME_LAT / HOME_LON in
// secrets.h: the average of a few fixes of the box at its parking spot), away again beyond HOME_LEAVE_M.
// Fixes at one spot spread over ~25 m.
#define HOME_ENTER_M            150.0f
#define HOME_LEAVE_M            300.0f
// Clock: set from the GPS (UTC date and time of an accepted fix) when it was never set, or is off by more.
#define CLOCK_GPS_MAX_SKEW_S    2

// ---- GPS
#define GPS_RAIL_SETTLE_MS      200     // modem rail switched on for the GPS: let it settle
#define GPS_CONT_WAIT_MS        15000   // car started, GPS already running: wait this long for a fix before a report
#define GPS_FIX_TIMEOUT_MS      60000   // L76K datasheet: hot start 2 s, cold start 30 s
#define GPS_MAX_HDOP            5.0f
#define GPS_CONFIRM_MS          10000   // parked, a fix that changes home/away: settle this long, then decide

// ---- GPS trace: every accepted fix is offered, and becomes a point at most every TRACE_GAP_S, once the car has
// moved TRACE_MIN_MOVE_M (or twice the fix's rough accuracy; below TRACE_STILL_KMH, TRACE_STILL_MAX_M: GPS wander
// at a stop is no movement). Sent with the next report as "trk", then cleared: about 0.5 KB more per report while
// driving. 48 points at most (trace::kMaxPoints): when full, every other point is dropped and the spacing
// doubles, up to TRACE_MAX_GAP_S.
#define TRACE_GAP_S             30
#define TRACE_MAX_GAP_S         480
#define TRACE_MIN_MOVE_M        25.0f
#define TRACE_STILL_KMH         3.0f
#define TRACE_STILL_MAX_M       100.0f

// ---- Whole wake cycle: hard deadline, then emergency deep sleep with every radio cut
#define CYCLE_DEADLINE_S        390

// ---- Crash loop guard: after this many abnormal resets in a row (panic, watchdog, brown-out),
// one wake does nothing and sleeps SAFE_MODE_SLEEP_S; the count restarts after any deep sleep.
#define CRASH_STREAK_SAFE_MODE  3
#define SAFE_MODE_SLEEP_S       (60 * 60)

// ---- Optional diagnostic box (OBD 3/8). Not implemented: this firmware is receive-only and holds the
// diagnostic transceiver unpowered whatever this says. Reserved for a later, separately reviewed build.
#define DIAG_ENABLED            0

// ---- Board revision quirks (bench fallbacks; leave 0 unless the bench says otherwise)
// Switching the modem rail on can brown the ESP32 out on battery. This firmware always starts it softly
// (lib/telemetry_core/rail.h, docs/modem-soft-start.md): not a setting. On V1.2 boards (T-A7670, T-A7608)
// LilyGO's own workaround is IO12 high right at boot, never needed on a V1.4: 1 brings it.
#ifndef MODEM_RAIL_AT_BOOT
#define MODEM_RAIL_AT_BOOT      0
#endif
// Between two switch-ons, the modem's capacitors topped up at every wake by the soft start's pulses alone, so that no
// switch-on starts with them empty (docs/firmware.md, "Switching the modem on"). About 0.3 s more per wake, ~7 mAh a
// day: about 45 days on the cell alone instead of 55. 0: the rail stays off between two switch-ons, as before 0.3.19.
#ifndef RAIL_TOPUP
#define RAIL_TOPUP              1
#endif
// Modem start: PWRKEY only, as the SIMCom manual requires (it forbids pulling RESET and PWRKEY one
// after the other). 1 = LilyGO's examples sequence (RESET pulse, then PWRKEY), if PWRKEY alone fails.
#ifndef MODEM_START_LILYGO_SEQUENCE
#define MODEM_START_LILYGO_SEQUENCE 0
#endif

// ---- Diagnostic build (env t-a7670g-diag): does the ESP32 brown out when the modem rail comes on, on the 18650
// alone? At home while the car does not supply us, every wake is a 4G trial with breadcrumbs (src/diag_lte.cpp,
// lib/telemetry_core/diag_core.h, docs/modem-soft-start.md); the records go out with every report ("dg").
#ifndef DIAG_LTE
#define DIAG_LTE                0
#endif
#define DIAG_MIN_MV             3700    // no trial below: production behaviour
#define DIAG_TRIALS_MAX         40      // then production behaviour (the records still go out); ~7 h
#define DIAG_MODEM_CUTS_MAX     2       // abnormal resets with the modem started (its flash): trials stop
#define DIAG_RAIL_WINDOW_US     60000   // fast sampling of the 18650 after the IO12 edge
#define DIAG_BUCK_ASSIST_MS     1500    // variant kBuck: how long our buck is on before the switch-on
#define DIAG_RAMP_T0_US         400     // variant kRamp: first pulse period (the gate relaxes in ~130 us)
#define DIAG_RAMP_T1_US         5       // last one: the gate held down, Q8 and Q11 fully on
#define DIAG_RAMP_MS            200     // length of the ramp
