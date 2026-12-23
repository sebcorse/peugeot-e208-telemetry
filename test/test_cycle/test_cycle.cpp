// The whole wake cycle (src/main.cpp, with the real report, state and trace) on the host, against a simulated car: CAN
// bus, speed, 4G coverage, GPS, 18650, modem. One process per boot: a deep sleep or a reset loses the RAM, as on the
// board, and only the RTC memory stays. Simulated time, made-up positions (45 N, 0 E).
//   pio test -e native -f test_cycle            SIM_LOG=1 for the event log, SIM_LOG=2 for the firmware's own logs too
#include <unity.h>

#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include <Arduino.h>

#include "can_raw.h"
#include "geo.h"
#include "policy.h"
#include "psa_can.h"
#include "trace.h"

#include "../../src/secrets_select.h"   // the example's placeholders: a test never reads the real ones
#undef HOME_LAT
#undef HOME_LON
#define HOME_LAT 45.0
#define HOME_LON 0.0

#include "../../src/state.cpp"
#include "../../src/trace_store.cpp"
#include "../../src/payload.cpp"
#include "../../src/main.cpp"

// ---------------------------------------------------------------- the world

static constexpr int64_t kEpoch = 1800000000;      // GPS time at the start of a scenario
static constexpr double  kCellMah = 3350.0;

enum Kind : uint8_t {
  kReport, kPostFailed, kModemOn, kModemOff, kGpsOn, kManifest, kInstalled, kConfirmed, kRolledBack, kSleep, kReset,
  kDeadline, kBad, kFault,
};
static const char* const kKindNames[] = {"report",    "POST FAILED", "modem on",    "modem off", "GPS on",
                                         "manifest",  "installed",   "confirmed",   "ROLLED BACK", "sleep",
                                         "RESET",     "DEADLINE",    "BAD",         "FAULT"};

struct Event {
  int64_t     ms;
  Kind        kind;
  Bus         bus;       // report
  bool        live;      // report
  bool        home;      // report
  int         value;     // report: trace points; sleep: seconds; reset: reason; fault: which one
  const char* what;      // bad; reset: "rail" for a switch-on after a long rest (Scenario::railDropRestS)
  // report: the switch-on fields (-1: null)
  int         railRestS, rstRestS, retries, retriesFailed;
  char        rstStep[12];
};

enum class Leave : uint8_t { None, Sleep, Restart, Crash };

struct World {
  int64_t ms;              // true time
  int64_t bootMs;
  int64_t clockAtMs;       // the ESP32's clock: clockBaseS at clockAtMs
  int64_t clockBaseS;
  double  mAh;
  double  modemOnMs, gpsOnMs;
  bool    rail, charge, gpsRun, modemPowered, modemBusy;
  int64_t railOffAtMs;     // the rail went off then, last
  int64_t chargedAtMs;     // its capacitors charged then, last: the rail going off, or a top-up (Scenario::topUpHelps)
  int     topUps;
  bool    topUpDropDone;
  bool    gpsHung;         // silent until its supply is cut
  double  gpsHeardMs;      // supply and sky, without a break
  int64_t gpsSinceMs;      // it gives positions since then, read or not (0: none)
  int64_t gpsFixAtMs;      // the latest one, over the boots (0: never)
  bool    pendingVerify;
  bool    faultDone[16];
  // How the boot ended
  Leave   leave;
  uint32_t sleepS;
  esp_reset_reason_t reason;
  // RTC memory
  uint8_t state[sizeof(PersistState)];
  uint8_t trace[sizeof(Stored)];
  // What happened
  int     n;
  Event   ev[20000];
  int     nPoints;
  int64_t points[20000];   // true time of the trace points received, ms
  double  worstPointS;     // trace points received, the car moving: how late or early their time is, at worst
};
static World* W = nullptr;

struct Phase {
  double untilMin;
  Bus    bus;
  float  kmh;
  bool   lte;
  bool   sky;
  float  socPerMin;        // charge
  bool   roof = false;     // under a roof: the GPS wanders
  bool   slow = false;     // poor coverage: half a minute to send a report
};
enum class Fault : uint8_t {
  Brownout, Panic, ModemHangs, PostHangs, PostFails, NewFirmware, DownloadHangs, DownloadFails, GpsHangs,
};
static const char* const kFaultNames[] = {"brown-out", "panic", "the modem hangs", "a POST hangs", "a POST fails",
                                          "a new version", "a download hangs", "a download fails", "the GPS hangs"};
struct FaultAt {
  double atMin;
  Fault  kind;
};
struct Scenario {
  std::vector<Phase>   phases;
  std::vector<FaultAt> faults;
  double               level = 0.75;   // of the 18650 at the start
  bool                 pendingVerify = false;
  double               coldS = 0;      // seconds more for a first position, the satellites' data being too old
  double               railDropRestS = 0;   // the rail browns the board out when it goes up after resting that long
  bool                 topUpHelps = true;   // ...a rest counted from its latest top-up (else from the rail going off)
  double               topUpDropRestS = 0;  // a top-up browns the board out after a rest that long
  bool                 clockRestarts = false;   // a brown-out starts the ESP32's clock again from 0, RTC memory kept
  double               topUpDropAtMin = 0;  // the first top-up from then on browns the board out, once
};
static Scenario S;
static int s_verbose = 0;

static void note(Kind k, int value = 0, const char* what = nullptr) {
  if (W->n < static_cast<int>(sizeof(W->ev) / sizeof(W->ev[0]))) {
    Event& e = W->ev[W->n++];
    e = Event{};
    e.ms = W->ms;
    e.kind = k;
    e.bus = Bus::Asleep;
    e.value = value;
    e.what = what;
  }
}
static void bad(const char* what) { note(kBad, 0, what); }
static void cutRail() {
  if (W->rail) W->railOffAtMs = W->chargedAtMs = W->ms;
  W->rail = false;
}

static const Phase& phaseAt(int64_t ms) {
  for (const Phase& p : S.phases) {
    if (static_cast<double>(ms) < p.untilMin * 60000.0) return p;
  }
  return S.phases.back();
}
// GPS wander measured in a garage, the car standing still for an hour and a half: {seconds, metres} from one trace point
// to the next. Played back and forth, over and over.
static double wanderAt(int64_t ms) {
  static const int kSteps[][2] = {
      {262, 29}, {120, 43}, {88, 25},  {146, 28}, {136, 27}, {168, 29}, {86, 29},  {130, 28}, {179, 28}, {63, 26}, {122, 55},
      {57, 44},  {434, 79}, {61, 56},  {63, 34},  {373, 26}, {123, 28}, {125, 72}, {61, 77},  {397, 38}, {219, 35}, {236, 30},
      {53, 32},  {50, 32},  {317, 27}, {520, 31}, {561, 28}, {93, 31},  {250, 42}, {45, 40},  {389, 59}};
  double at = 0, off = 0;
  for (size_t i = 0;; i = (i + 1) % (sizeof(kSteps) / sizeof(kSteps[0]))) {
    at += kSteps[i][0] * 1000.0;
    if (at > static_cast<double>(ms)) return off;
    off += off > 0 ? -kSteps[i][1] : kSteps[i][1];
  }
}
static double integral(int64_t ms, bool distance) {
  double from = 0, sum = 0;
  for (const Phase& p : S.phases) {
    const double to = std::min(static_cast<double>(ms), p.untilMin * 60000.0);
    if (to > from) sum += (to - from) * (distance ? p.kmh / 3600.0 : p.socPerMin / 60000.0);
    from = p.untilMin * 60000.0;
    if (static_cast<double>(ms) <= from) break;
  }
  return sum;                                    // metres (km/h x ms / 3600), or points of SOC
}
static double metresAt(int64_t ms) { return integral(ms, true); }
static float socAt(int64_t ms) {
  const double v = 60.0 - metresAt(ms) / 3000.0 + integral(ms, false);
  return static_cast<float>(std::round(std::min(v, 100.0) * 10.0) / 10.0);
}

// Li-ion at rest: 3.45 V at 18 %, 4.0 V at 80 %, straight in between; internal resistance 0.1 ohm.
static double cellVolts(double loadMa) {
  const double level = W->mAh / kCellMah;
  return 3.29 + 0.8871 * level - 0.0001 * loadMa;
}
static double loadMa(bool asleep) {
  double ma = asleep ? 0.25 : 50.0;
  if (W->gpsRun && W->rail) ma += 30.0;
  if (W->modemPowered) ma += W->modemBusy ? 200.0 : 30.0;
  if (W->charge) ma -= 450.0;
  return ma;
}
// The receiver gives its first position after 9 s of supply and sky without a break, S.coldS more if the satellites'
// data it has are over two hours old: its backup supply keeps them. Read or not: the modem may be busy.
static void receiverRuns(int64_t dtMs) {
  const bool on = W->gpsRun && W->rail && !W->gpsHung;
  const bool hears = on && phaseAt(W->ms).sky;
  if (!on) W->gpsSinceMs = 0;
  W->gpsHeardMs = hears ? W->gpsHeardMs + static_cast<double>(dtMs) : 0.0;
  const bool cold = W->gpsFixAtMs == 0 || W->ms - W->gpsFixAtMs > 2 * 3600000LL;
  if (W->gpsSinceMs == 0 && W->gpsHeardMs >= 9000.0 + (cold ? S.coldS * 1000.0 : 0.0)) W->gpsSinceMs = W->ms;
  if (hears && W->gpsSinceMs != 0) W->gpsFixAtMs = W->ms;
}
static void spend(int64_t dtMs, bool asleep) {
  receiverRuns(dtMs);
  W->mAh -= loadMa(asleep) * static_cast<double>(dtMs) / 3600000.0;
  if (W->mAh > kCellMah) W->mAh = kCellMah;
  if (W->modemPowered) W->modemOnMs += static_cast<double>(dtMs);
  if (W->gpsRun && W->rail) W->gpsOnMs += static_cast<double>(dtMs);
}

[[noreturn]] static void leave(Leave how, uint32_t sleepS, esp_reset_reason_t reason) {
  W->leave = how;
  W->sleepS = sleepS;
  W->reason = reason;
  memcpy(W->state, &g_st, sizeof(g_st));
  memcpy(W->trace, &s_trace, sizeof(s_trace));
  fflush(stdout);
  _exit(0);
}

namespace power {
static int64_t s_deadlineMs = -1;
static bool    s_restartInstead = false;
[[noreturn]] static void sleepNow(uint32_t seconds, bool deadline = false) {
  if (W->modemPowered) bad("the modem's supply cut while it runs");
  if (W->rail) switchon::railOff(!deadline);     // power.cpp, modemSafe()
  cutRail();
  W->gpsRun = W->modemPowered = W->modemBusy = W->gpsHung = false;
  g_st.crashStreak = 0;
  if (s_restartInstead) {
    note(kRolledBack);
    W->pendingVerify = false;
    leave(Leave::Restart, 0, ESP_RST_SW);
  }
  note(kSleep, static_cast<int>(seconds));
  leave(Leave::Sleep, seconds, ESP_RST_DEEPSLEEP);
}
}  // namespace power

namespace sim {

uint32_t cpuMhz = 240;

uint32_t millisNow() { return static_cast<uint32_t>(W->ms - W->bootMs); }
int64_t  clockS() { return W->clockBaseS + (W->ms - W->clockAtMs) / 1000; }
void     setClockS(int64_t s) {
  W->clockBaseS = s;
  W->clockAtMs = W->ms;
}
void logLine(const char* fmt, va_list ap) {
  if (s_verbose < 2) return;
  printf("%8.2f min   ", static_cast<double>(W->ms) / 60000.0);
  vprintf(fmt, ap);
}
[[noreturn]] void restart() {
  if (W->modemPowered) bad("restarted with the modem on");
  cutRail();
  W->gpsRun = W->charge = W->modemPowered = W->gpsHung = false;
  leave(Leave::Restart, 0, ESP_RST_SW);
}
[[noreturn]] static void crash(esp_reset_reason_t why, const char* what = nullptr) {
  note(kReset, why, what);
  cutRail();
  if (why == ESP_RST_BROWNOUT && S.clockRestarts) setClockS(0);
  W->gpsRun = W->charge = W->modemPowered = W->modemBusy = W->gpsHung = false;
  leave(Leave::Crash, 0, why);
}

static bool fault(Fault kind) {                  // due and not used yet
  for (size_t i = 0; i < S.faults.size(); i++) {
    if (S.faults[i].kind != kind || W->faultDone[i] || static_cast<double>(W->ms) < S.faults[i].atMin * 60000.0) continue;
    W->faultDone[i] = true;
    note(kFault, static_cast<int>(kind));
    return true;
  }
  return false;
}

void advance(uint32_t ms) {
  int64_t left = ms;
  while (left > 0) {                             // by steps of 100 ms: resets and deadline fall in between
    const int64_t step = std::min<int64_t>(left, 100);
    spend(step, false);
    W->ms += step;
    left -= step;
    const bool brownout = fault(Fault::Brownout);
    if (brownout || fault(Fault::Panic)) crash(brownout ? ESP_RST_BROWNOUT : ESP_RST_PANIC);
    if (power::s_deadlineMs >= 0 && W->ms >= power::s_deadlineMs) {   // power.cpp, onDeadline()
      note(kDeadline);
      g_st.deadlineHits++;
      g_st.pending = true;
      W->modemPowered = false;                   // long PWRKEY press, then the time it takes
      power::sleepNow(SLEEP_AFTER_DEADLINE_S, true);
    }
  }
}

}  // namespace sim

esp_reset_reason_t esp_reset_reason() { return W->reason; }
esp_sleep_wakeup_cause_t esp_sleep_get_wakeup_cause() {
  return W->reason == ESP_RST_DEEPSLEEP ? ESP_SLEEP_WAKEUP_TIMER : ESP_SLEEP_WAKEUP_UNDEFINED;
}

// ---------------------------------------------------------------- the board and the modules around main.cpp

namespace power {
void earlyBoot(bool coldBoot) {
  modemSafe();
  gpsRun(false);
  if (coldBoot) setCharge(false);
}
void     armDeadline(uint32_t seconds) { s_deadlineMs = W->ms + seconds * 1000LL; }
void     extendDeadline(uint32_t seconds) { s_deadlineMs = W->ms + seconds * 1000LL; }
uint32_t secondsLeft() { return static_cast<uint32_t>(std::max<int64_t>(0, (s_deadlineMs - W->ms) / 1000)); }
uint16_t batteryMv() { return static_cast<uint16_t>(cellVolts(loadMa(false)) * 1000.0); }
void     canTransceiver(bool) {}
void     setCharge(bool on) { W->charge = on; }
void     gpsRun(bool run) { W->gpsRun = run; }
void     outRelease(int, int) {}
static void railOn() {                           // power.cpp: its pulses were validated at full speed only
  if (!W->rail && sim::cpuMhz != 240) bad("the modem's supply switched on with the CPU slowed down");
  if (!W->rail) {
    switchon::railUp();                          // power.cpp, railUp(): before the pulses...
    switchon::railEdge();                        // ...and after them
    // As in the night of 21 to 22 December 2026: after a long rest, the switch-on browns the board out.
    const int64_t restMs = W->ms - (S.topUpHelps ? W->chargedAtMs : W->railOffAtMs);
    if (S.railDropRestS > 0 && static_cast<double>(restMs) >= S.railDropRestS * 1000.0) {
      W->rail = true;                            // for a moment: off again with the reset
      sim::crash(ESP_RST_BROWNOUT, "rail");
    }
  }
  W->rail = true;
}
void railTopUp() {                               // power.cpp: the pulses alone, the rail staying off
  if (W->rail) return;
  if (sim::cpuMhz != 240) bad("the rail topped up with the CPU slowed down");
  if (W->reason == ESP_RST_BROWNOUT || W->reason == ESP_RST_PANIC) bad("a top-up on the boot after an abnormal reset");
  switchon::step(switchon::kTopUp);
  W->topUps++;
  sim::advance(300);
  if (S.topUpDropRestS > 0 && static_cast<double>(W->ms - W->chargedAtMs) >= S.topUpDropRestS * 1000.0) {
    sim::crash(ESP_RST_BROWNOUT, "topup");
  }
  if (S.topUpDropAtMin > 0 && !W->topUpDropDone && static_cast<double>(W->ms) >= S.topUpDropAtMin * 60000.0) {
    W->topUpDropDone = true;
    sim::crash(ESP_RST_BROWNOUT, "topup");
  }
  if (S.topUpHelps) W->chargedAtMs = W->ms;
  switchon::step(switchon::kOff);
}
void gpsRailOn(bool) {
  if (!W->rail) note(kGpsOn);
  railOn();
}
void modemRailOn(bool) { railOn(); }
void modemSafe() {
  if (W->modemPowered) bad("the modem's supply cut while it runs");
  if (W->rail) switchon::railOff(true);          // not at boot: setup() reads first where a reset stopped
  cutRail();
  W->gpsHung = false;
}
void deepSleep(uint32_t seconds) { sleepNow(seconds); }
void restartInsteadOfSleep(bool on) { s_restartInstead = on; }
}  // namespace power

namespace can {
Snapshot sniff(uint32_t probeMs, uint32_t windowMs, canraw::Frames* raw, uint32_t) {
  Snapshot s{};
  s.driverOk = true;
  s.cabinC = NAN;
  s.bms = psa::BmsReading{false, NAN, false, NAN};
  const Bus b = phaseAt(W->ms).bus;
  s.listenMs = b == Bus::Asleep ? probeMs : (b == Bus::Awake ? windowMs : (raw != nullptr ? 1100 : 100));
  sim::advance(s.listenMs);
  if (b == Bus::Asleep) return s;
  s.frames = 100;
  if (b == Bus::Awake) return s;
  s.bmsSeen = true;
  s.bms = psa::BmsReading{true, socAt(W->ms), true, 396.0f};
  const uint8_t d[8] = {0, 0x80, 0xB1, 0x26, 0, 0xC3, 0x50, 0xFE};
  if (raw != nullptr) canraw::offer(*raw, 0x552, 8, d);
  return s;
}
}  // namespace can

namespace gps {
static int64_t s_startMs = -1;
static int64_t s_lastFixMs = 0;
static int64_t s_lastReadMs = 0;
static constexpr int64_t kBufferMs = 4200;       // the UART's buffer at 9600 baud: once full, what comes next is lost

void start() {
  if (!W->rail) bad("GPS started without its supply");
  power::gpsRun(true);
  s_startMs = W->ms;
  s_lastFixMs = 0;
  s_lastReadMs = W->ms;
  W->gpsHeardMs = 0;
  W->gpsSinceMs = 0;
}
void stop() {
  s_startMs = -1;
  power::gpsRun(false);
}
static bool hung() {
  if (!W->gpsHung && s_startMs >= 0 && sim::fault(Fault::GpsHangs)) W->gpsHung = true;
  return W->gpsHung;
}
// The latest fix that the buffer holds: an old one if it has not been read for long.
static bool fresh(Fix& f) {
  const int64_t at = std::min(W->ms, s_lastReadMs + kBufferMs);
  s_lastReadMs = W->ms;
  if (hung() || W->gpsSinceMs == 0 || at < W->gpsSinceMs || !phaseAt(at).sky || at - s_lastFixMs < 1000) return false;
  s_lastFixMs = at;
  f.valid = true;
  const bool roof = phaseAt(at).roof;
  f.lat = HOME_LAT + (metresAt(at) + (roof ? wanderAt(at) : 0.0)) / 111195.0;
  f.lon = HOME_LON;
  f.speedValid = true;
  f.speedKmh = roof ? 4.0f : phaseAt(at).kmh;
  f.accM = 5.0f;
  f.sats = 12;
  f.utcValid = true;
  f.utc = kEpoch + at / 1000;
  return true;
}
bool poll(Fix& out) { return fresh(out); }
void drop() { s_lastReadMs = W->ms; }
uint32_t chars() {                               // a silent receiver: the count no longer moves
  static uint32_t n = 0;
  if (!hung() && s_startMs >= 0 && W->rail) n = static_cast<uint32_t>(W->ms);
  return n;
}
Fix acquire(uint32_t timeoutMs) {
  Fix f{};
  const int64_t t0 = W->ms;
  drop();
  while (!fresh(f) && W->ms - t0 < timeoutMs) sim::advance(100);
  f.waitedMs = static_cast<uint32_t>(W->ms - t0);
  return f;
}
}  // namespace gps

namespace netcell {                              // same behaviour as net_cell.cpp, seen from main.cpp
static bool s_session = false;
static bool s_hung = false;

bool powered() { return W->modemPowered; }
bool connected() { return s_session; }

static bool waitNetwork(uint32_t timeoutMs) {
  for (const int64_t t0 = W->ms; !phaseAt(W->ms).lte;) {
    if (W->ms - t0 >= timeoutMs) return false;
    sim::advance(1000);
  }
  return true;
}
static bool hung() {
  if (!s_hung && sim::fault(Fault::ModemHangs)) s_hung = true;
  return s_hung;
}

Status up(uint32_t budgetMs, uint32_t) {
  Status st{false, false, 99, -1, "boot", 0};
  const int64_t t0 = W->ms;
  if (s_session) {
    if (hung()) {
      sim::advance(3000);
      s_session = false;
      st.stage = "silent";
    } else {
      sim::advance(300);
      st.up = st.registered = waitNetwork(CELL_RESUME_REG_MS);
      st.stage = st.up ? "up" : "register";
    }
    st.ms = static_cast<uint32_t>(W->ms - t0);
    return st;
  }
  switchon::step(switchon::kModemStart);
  power::modemRailOn();
  W->modemPowered = W->modemBusy = true;
  note(kModemOn);
  sim::advance(2000);
  switchon::step(switchon::kModemStart);
  sim::advance(16000);
  switchon::step(switchon::kModemOn);
  st.stage = "register";
  if (waitNetwork(std::min<uint32_t>(90000, budgetMs))) {
    sim::advance(8000);
    st.up = st.registered = s_session = true;
    st.stage = "up";
    st.csq = 20;
    st.reg = 1;
  }
  W->modemBusy = false;
  st.ms = static_cast<uint32_t>(W->ms - t0);
  return st;
}

static int numberAfter(const char* json, const char* key) {
  const char* p = strstr(json, key);
  return p == nullptr ? -1 : atoi(p + strlen(key));
}
static int fieldInt(const char* json, const char* key) {   // -1: missing or null
  const char* p = strstr(json, key);
  if (p == nullptr) return -1;
  p += strlen(key);
  return strncmp(p, "null", 4) == 0 ? -1 : atoi(p);
}

int httpsPostJson(const char*, const char* json) {
  if (!W->modemPowered || !s_session) bad("a report without a session");
  W->modemBusy = true;
  if (sim::fault(Fault::PostHangs)) sim::advance(10000000);
  const bool fails = hung() || !phaseAt(W->ms).lte || sim::fault(Fault::PostFails);
  sim::advance(fails ? 30000 : (phaseAt(W->ms).slow ? 32000 : 4500));
  W->modemBusy = false;
  if (fails) {
    note(kPostFailed);
    return -1;
  }
  const size_t len = strlen(json);
  if (len < 100 || json[len - 1] != '}' || strstr(json, "\"trk\":[") == nullptr) bad("report cut short");
  note(kReport);
  Event& e = W->ev[W->n - 1];
  e.bus = strstr(json, "\"bus\":\"hv\"") ? Bus::HvUp : (strstr(json, "\"bus\":\"awake\"") ? Bus::Awake : Bus::Asleep);
  e.live = strstr(json, "\"live\":true") != nullptr;
  e.home = strstr(json, "\"loc\":\"home\"") != nullptr;
  e.railRestS = fieldInt(json, "\"rail_rest_s\":");
  e.rstRestS = fieldInt(json, "\"rst_rest_s\":");
  e.retries = fieldInt(json, "\"retry_1min\":");
  e.retriesFailed = fieldInt(json, "\"retry_1min_failed\":");
  const char* step = strstr(json, "\"rst_step\":\"");
  if (step != nullptr) sscanf(step + strlen("\"rst_step\":\""), "%11[a-z_]", e.rstStep);
  const int64_t ts = numberAfter(json, "\"ts\":");
  for (const char* p = strstr(json, "\"trk\":[") + 7; (p = strchr(p, '[')) != nullptr; ++p) {
    e.value++;
    int age = 0;
    double lat = 0;
    if (ts <= 0 || W->nPoints >= 20000 || sscanf(p, "[%d,%lf", &age, &lat) != 2) continue;
    const int64_t at = (ts - age - kEpoch) * 1000;
    W->points[W->nPoints++] = at;
    const Phase& ph = phaseAt(at);
    if (ph.kmh < 20 || phaseAt(at - 60000).kmh != ph.kmh || phaseAt(at + 60000).kmh != ph.kmh) continue;
    const double lateM = metresAt(at) - (lat - HOME_LAT) * 111195.0;
    W->worstPointS = std::max(W->worstPointS, std::fabs(lateM) / (ph.kmh / 3.6));
  }
  return 200;
}

void down() {
  if (!W->modemPowered) bad("modem switched off twice");
  switchon::step(switchon::kModemOff);
  s_session = false;
  s_hung = false;
  sim::advance(12500);
  W->modemPowered = false;
  power::modemSafe();
  note(kModemOff);
}
}  // namespace netcell

extern "C" bool verifyRollbackLater() { return true; }

namespace ota {
bool pendingVerify() { return W->pendingVerify; }
bool markValid() {
  W->pendingVerify = false;
  note(kConfirmed);
  return true;
}
bool applyFromLte(uint16_t) {
  if (!netcell::connected()) bad("manifest read without a session");
  note(kManifest);
  sim::advance(4000);
  const bool hangs = sim::fault(Fault::DownloadHangs);
  const bool fails = !hangs && sim::fault(Fault::DownloadFails);
  if (!hangs && !fails && !sim::fault(Fault::NewFirmware)) return false;
  power::extendDeadline(OTA_LTE_TIME_S);
  if (hangs) sim::advance(10000000);
  if (fails) {                                   // almost 6 minutes without a look at the GPS
    sim::advance(350000);
    return false;
  }
  sim::advance(150000);
  note(kInstalled);
  W->pendingVerify = true;
  return true;
}
}  // namespace ota

// ---------------------------------------------------------------- running a scenario

struct Run {
  std::vector<Event>   ev;
  std::vector<int64_t> points;
  PersistState         st;
  double               level, modemMin, gpsMin, worstPointS;
  int                  topUps;
};

static Run play(const Scenario& sc) {
  S = sc;
  memset(W, 0, sizeof(*W));
  W->mAh = kCellMah * sc.level;
  W->reason = ESP_RST_POWERON;
  W->pendingVerify = sc.pendingVerify;
  const int64_t endMs = static_cast<int64_t>(sc.phases.back().untilMin * 60000.0);
  while (W->ms < endMs) {
    W->ms += 300;                                // bootloader and start-up
    W->bootMs = W->ms;
    W->leave = Leave::None;
    fflush(stdout);
    const pid_t pid = fork();
    if (pid == 0) {
      memcpy(&g_st, W->state, sizeof(g_st));
      memcpy(&s_trace, W->trace, sizeof(s_trace));
      alarm(20);                                 // a loop that never lets time go by
      setup();
      _exit(1);                                  // setup() never returns
    }
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0 || W->leave == Leave::None) {
      bad("the firmware stopped by itself");
      break;
    }
    if (W->leave == Leave::Sleep) {
      spend(W->sleepS * 1000LL, true);
      W->ms += W->sleepS * 1000LL;
    } else {
      memset(W->trace, 0, sizeof(W->trace));     // RTC_SLOW_ATTR: only a deep sleep keeps it
    }
  }
  Run r;
  r.ev.assign(W->ev, W->ev + W->n);
  r.points.assign(W->points, W->points + W->nPoints);
  std::sort(r.points.begin(), r.points.end());
  memcpy(&r.st, W->state, sizeof(r.st));
  r.level = W->mAh / kCellMah;
  r.modemMin = W->modemOnMs / 60000.0;
  r.gpsMin = W->gpsOnMs / 60000.0;
  r.worstPointS = W->worstPointS;
  r.topUps = W->topUps;
  if (s_verbose > 0) {
    for (const Event& e : r.ev) {
      if (e.kind == kSleep && e.value <= 60 && s_verbose < 2) continue;
      printf("%8.2f min  %-12s", static_cast<double>(e.ms) / 60000.0, kKindNames[e.kind]);
      if (e.kind == kReport) {
        printf(" %-6s %-4s %s %d points", policy::busName(e.bus), e.home ? "home" : "away", e.live ? "live" : "    ", e.value);
      } else if (e.kind == kSleep || e.kind == kReset) {
        printf(" %d", e.value);
      } else if (e.kind == kFault) {
        printf(" %s", kFaultNames[e.value]);
      } else if (e.what != nullptr) {
        printf(" %s", e.what);
      }
      printf("\n");
    }
    printf("cell %.0f %%, modem on %.1f min, GPS on %.1f min, trace points up to %.0f s off\n", r.level * 100.0, r.modemMin,
           r.gpsMin, r.worstPointS);
  }
  return r;
}

static double minutes(int64_t ms) { return static_cast<double>(ms) / 60000.0; }

static int count(const Run& r, Kind k, double fromMin = 0, double toMin = 1e9) {
  int n = 0;
  for (const Event& e : r.ev) n += e.kind == k && minutes(e.ms) >= fromMin && minutes(e.ms) < toMin;
  return n;
}
// Longest time without a report between two moments, both ends included.
static double longestGap(const Run& r, double fromMin, double toMin) {
  double last = fromMin, gap = 0;
  for (const Event& e : r.ev) {
    const double m = minutes(e.ms);
    if (e.kind != kReport || m < fromMin || m > toMin) continue;
    gap = std::max(gap, m - last);
    last = m;
  }
  return std::max(gap, toMin - last);
}
static double longestPointGap(const Run& r, double fromMin, double toMin) {
  double last = fromMin, gap = 0;
  for (const int64_t p : r.points) {
    const double m = minutes(p);
    if (m < fromMin || m > toMin) continue;
    gap = std::max(gap, m - last);
    last = m;
  }
  return std::max(gap, toMin - last);
}
static const Event* firstReport(const Run& r, double fromMin, Bus bus) {
  for (const Event& e : r.ev) {
    if (e.kind == kReport && e.bus == bus && minutes(e.ms) >= fromMin) return &e;
  }
  return nullptr;
}
// Just before the 4G session of the first report sent with the car on: a wake a minute, it may or may not have found the
// car awake just before, and reported that too.
static double carOnAt(const Run& r) {
  const Event* e = firstReport(r, 11, Bus::HvUp);
  return e != nullptr ? minutes(e->ms) - 0.9 : 0;
}
static void nothingBad(const Run& r) {
  for (const Event& e : r.ev) TEST_ASSERT_TRUE_MESSAGE(e.kind != kBad, e.what);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(3, r.worstPointS, "each trace point where the car was at that time");
}

// Parked at home, opened, switched on, `drive`, switched off, then parked.
static Scenario trip(std::vector<Phase> drive, double parkedMin = 60) {
  Scenario s;
  s.phases = {{10, Bus::Asleep, 0, true, true, 0}, {11, Bus::Awake, 0, true, true, 0}, {13, Bus::HvUp, 0, true, true, 0}};
  double t = 13;
  for (Phase p : drive) {
    t += p.untilMin;                             // a length here
    p.untilMin = t;
    s.phases.push_back(p);
  }
  s.phases.push_back({t + 5, Bus::Awake, 0, true, true, 0});
  s.phases.push_back({t + 5 + parkedMin, Bus::Asleep, 0, true, true, 0});
  return s;
}

// ---------------------------------------------------------------- scenarios

static void test_trip_followed_every_minute() {
  const Run r = play(trip({{30, Bus::HvUp, 50, true, true, 0}}));     // on the road from 13 to 43 min
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kModemOn, carOnAt(r), 43.6), "one 4G session for the whole trip, its end included");
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kGpsOn, carOnAt(r), 43.6), "the GPS never stops");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.3, longestGap(r, 14.5, 43));
  TEST_ASSERT_GREATER_OR_EQUAL_INT(28, count(r, kReport, 13, 43));
  TEST_ASSERT_LESS_OR_EQUAL_INT(33, count(r, kReport, 13, 43));       // home limit crossed: one more
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(0.7, longestPointGap(r, 13.5, 43));
  const Event* off = firstReport(r, 43, Bus::Awake);
  TEST_ASSERT_NOT_NULL(off);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(43.6, minutes(off->ms), "switched off: told within half a minute");
  TEST_ASSERT_TRUE(off->live);
  TEST_ASSERT_LESS_OR_EQUAL_INT_MESSAGE(6, count(r, kManifest, carOnAt(r), 43.6), "the manifest is not read every minute");
  TEST_ASSERT_GREATER_OR_EQUAL_INT(3, count(r, kManifest, carOnAt(r), 43.6));
  TEST_ASSERT_FALSE(r.st.live);
  TEST_ASSERT_EQUAL_UINT8(0, r.st.liveCrashes);
}

static void test_red_lights_and_a_short_dead_zone() {
  const Run r = play(trip({{8, Bus::HvUp, 40, true, true, 0},
                           {3, Bus::HvUp, 0, true, true, 0},          // 21 to 24: standing still
                           {6, Bus::HvUp, 40, true, true, 0},
                           {1.5, Bus::HvUp, 80, false, false, 0},     // 30 to 31.5: a tunnel
                           {8, Bus::HvUp, 60, true, true, 0}}));
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kModemOn, carOnAt(r), 39.9), "neither the light nor the tunnel ends the session");
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, count(r, kReport, 22.5, 24), "standing still: nothing to say");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(2.2, longestGap(r, 24, 30));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(3.0, longestGap(r, 29, 39), "back soon after the tunnel");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(2.0, longestPointGap(r, 24.6, 39));
}

static void test_poor_coverage() {
  const Run r = play(trip({{30, Bus::HvUp, 50, true, true, 0, false, true}}));   // half a minute per report
  nothingBad(r);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(1.6, longestGap(r, 15, 43), "slower, but not one minute out of two");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.2, longestPointGap(r, 14, 43));
}

// The last report of a trip, the one that says the car is parked: nothing of the session kept up on the road may make
// it wait for the back-off, an hour.
static void parkedReportSoon(Scenario s, double offMin, double fromMin) {
  const Run r = play(s);
  nothingBad(r);
  for (const Event& e : r.ev) {
    if (e.kind != kReport || e.bus == Bus::HvUp || minutes(e.ms) < offMin) continue;
    TEST_ASSERT_LESS_OR_EQUAL_FLOAT(fromMin + 3.0, minutes(e.ms));
    return;
  }
  TEST_FAIL_MESSAGE("the car parked: never told");
}
static void test_switched_off_where_the_network_is_missing() {
  Scenario s = trip({{15, Bus::HvUp, 50, true, true, 0}, {2, Bus::HvUp, 20, false, false, 0}});
  s.phases.insert(s.phases.end() - 2, Phase{31, Bus::Awake, 0, false, false, 0});     // off at 30, network back at 31
  parkedReportSoon(s, 30, 31);
}
static void test_switched_off_when_the_modem_hangs() {
  Scenario s = trip({{15, Bus::HvUp, 50, true, true, 0}});
  s.faults = {{28, Fault::ModemHangs}};
  parkedReportSoon(s, 28, 28);
}
static void test_switched_off_when_the_report_fails() {
  Scenario s = trip({{15, Bus::HvUp, 50, true, true, 0}});
  s.faults = {{28, Fault::PostFails}};
  parkedReportSoon(s, 28, 28);
}

static void test_long_dead_zone() {
  const Run r = play(trip({{8, Bus::HvUp, 60, true, true, 0},
                           {12, Bus::HvUp, 60, false, true, 0},       // 21 to 33: no network, GPS fine
                           {10, Bus::HvUp, 60, true, true, 0}}));
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(0, count(r, kReport, 21.2, 33));
  const Event* back = firstReport(r, 33, Bus::HvUp);
  TEST_ASSERT_NOT_NULL(back);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(34.3, minutes(back->ms), "a minute after the network is back");
  TEST_ASSERT_GREATER_OR_EQUAL_INT_MESSAGE(20, back->value, "with the whole trace of the dead zone");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.0, longestPointGap(r, 14, 43));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.3, longestGap(r, 34.3, 43));
}

// After hours without satellites, the receiver needs its supply for minutes on end before its first position.
static double firstPointAfter(const Run& r, double fromMin) {
  for (const int64_t p : r.points) {
    if (minutes(p) >= fromMin) return minutes(p);
  }
  return 1e9;
}
static void test_first_position_after_a_long_stop() {
  for (const double cold : {30.0, 120.0, 280.0, 500.0, 900.0, 1100.0}) {
    Scenario s = trip({{40, Bus::HvUp, 50, true, true, 0}});          // on at 11, on the road from 13 to 53 min
    s.coldS = cold;
    const Run r = play(s);
    nothingBad(r);
    const double found = firstPointAfter(r, 11);
    TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(11.2 + cold / 60.0 + 1.3, found, "as soon as the receiver can");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kGpsOn, 11, 53), "its supply never cut");
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kModemOn, carOnAt(r), 53), "one 4G session, found or not");
    TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(1.3, longestGap(r, found + 2.2, 53), "followed every minute from there on");
  }
}
static void test_long_search_without_network() {
  Scenario s = trip({{12, Bus::HvUp, 50, false, true, 0}, {25, Bus::HvUp, 50, true, true, 0}});   // network back at 25
  s.phases[1].lte = s.phases[2].lte = false;
  s.coldS = 140;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(17.5, firstPointAfter(r, 11), "during the second try of the 4G");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.3, longestGap(r, 29, 50));
}
static void test_no_sky_at_all() {                                    // 4 h of charge in an underground car park
  Scenario s = trip({{240, Bus::HvUp, 0, true, false, 0.15f}});
  s.phases[1].sky = s.phases[2].sky = false;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(20, count(r, kReport, 13, 253));   // every 10 min
  TEST_ASSERT_LESS_OR_EQUAL_INT(25, count(r, kReport, 13, 253));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(45, r.modemMin, "4G off between two reports after the first 20 minutes");
  TEST_ASSERT_GREATER_OR_EQUAL_INT_MESSAGE(25, count(r, kGpsOn, 13, 253), "the receiver started afresh now and then");
  TEST_ASSERT_LESS_OR_EQUAL_INT(60, count(r, kGpsOn, 13, 253));
}
static void test_receiver_that_hangs_while_it_searches() {
  Scenario s = trip({{40, Bus::HvUp, 50, true, true, 0}});
  s.coldS = 200;
  s.faults = {{12, Fault::GpsHangs}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(21.5, firstPointAfter(r, 11), "its supply cut after 5 minutes, not 20");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.3, longestGap(r, 25, 53));
}

// While charging, one cycle in two starts the receiver afresh, and the next may start the modem for a report: a reset
// then is no fault of live mode. In a long search, it is.
static void test_resets_while_charging_are_no_live_crashes() {
  for (const double at : {33.1, 33.3, 33.5, 33.7, 33.9}) {
    Scenario s = trip({{60, Bus::HvUp, 0, true, true, 0.15f}});
    s.faults = {{at, Fault::Panic}, {at + 14, Fault::Panic}};
    const Run r = play(s);
    nothingBad(r);
    TEST_ASSERT_EQUAL_INT(2, count(r, kReset));
    TEST_ASSERT_EQUAL_UINT8(0, r.st.liveCrashes);
  }
}
static void test_reset_in_a_long_search_counts() {
  Scenario s = trip({{12, Bus::HvUp, 50, false, true, 0}, {20, Bus::HvUp, 50, true, true, 0}});
  s.phases[1].lte = s.phases[2].lte = false;
  s.coldS = 600;
  s.faults = {{16, Fault::Panic}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(1, count(r, kReset));
  TEST_ASSERT_EQUAL_UINT8(1, r.st.liveCrashes);
}
// Two of them: for a day, the GPS cut every minute again, as before 0.3.19.
static void test_no_long_search_after_two_live_crashes() {
  Scenario s = trip({{30, Bus::HvUp, 50, true, true, 0}}, 180);     // two crashes on the road, then 3 h parked
  s.faults = {{20, Fault::Brownout}, {30, Fault::Panic}};
  const double t = s.phases.back().untilMin;
  s.phases.push_back({t + 1, Bus::Awake, 0, true, true, 0});
  s.phases.push_back({t + 31, Bus::HvUp, 50, true, true, 0});
  s.phases.push_back({t + 36, Bus::Awake, 0, true, true, 0});
  s.phases.push_back({t + 60, Bus::Asleep, 0, true, true, 0});
  s.coldS = 240;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_UINT8(2, r.st.liveCrashes);
  TEST_ASSERT_GREATER_OR_EQUAL_INT_MESSAGE(8, count(r, kGpsOn, t + 1, t + 12), "its supply cut every minute");
}

static void test_charging_keeps_its_slow_pace() {
  const Run r = play(trip({{240, Bus::HvUp, 0, true, true, 0.15f}})); // 4 h, a point every 7 min
  nothingBad(r);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(20, count(r, kReport, 13, 253));   // every 10 min
  TEST_ASSERT_LESS_OR_EQUAL_INT(25, count(r, kReport, 13, 253));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(30, r.modemMin, "4G off between two reports");
}

static void test_charging_under_a_roof_is_no_trip() {
  const Run r = play(trip({{240, Bus::HvUp, 0, true, true, 0.15f, true}}));   // the same charge in a garage
  nothingBad(r);
  TEST_ASSERT_GREATER_OR_EQUAL_INT_MESSAGE(20, static_cast<int>(r.points.size()), "the GPS does wander");
  TEST_ASSERT_LESS_OR_EQUAL_INT_MESSAGE(25, count(r, kReport, 13, 253), "wander is no movement");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(30, r.modemMin, "4G off between two reports");
}

static void test_a_stop_with_the_car_on() {
  const Run r = play(trip({{10, Bus::HvUp, 40, true, true, 0},
                           {15, Bus::HvUp, 0, true, true, 0},         // 23 to 38: waiting
                           {10, Bus::HvUp, 40, true, true, 0}}));
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kModemOff, 27, 31), "4G off after 5 minutes");
  TEST_ASSERT_LESS_OR_EQUAL_INT(2, count(r, kReport, 24.5, 38));
  const Event* again = firstReport(r, 38, Bus::HvUp);
  TEST_ASSERT_NOT_NULL(again);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(41.5, minutes(again->ms), "followed again soon after it leaves");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.3, longestGap(r, minutes(again->ms) + 1.6, 48));
}

static void test_modem_that_stops_answering() {
  Scenario s = trip({{30, Bus::HvUp, 50, true, true, 0}});
  s.faults = {{25, Fault::ModemHangs}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(2, count(r, kModemOn, carOnAt(r), 43.6), "started again from scratch, once");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(3.5, longestGap(r, 24, 43));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.3, longestGap(r, 30, 43));
  TEST_ASSERT_EQUAL_UINT8(0, r.st.liveCrashes);
}

static void test_crashes_bring_the_old_pace_back() {
  Scenario s = trip({{60, Bus::HvUp, 50, true, true, 0}}, 30);
  s.faults = {{20, Fault::Brownout}, {30, Fault::Panic}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(2, count(r, kReset));
  TEST_ASSERT_EQUAL_UINT8(2, r.st.liveCrashes);
  TEST_ASSERT_GREATER_OR_EQUAL_INT_MESSAGE(4, count(r, kReport, 23, 30), "live again after the first one");
  TEST_ASSERT_GREATER_OR_EQUAL_INT(3, count(r, kReport, 33, 73));
  TEST_ASSERT_LESS_OR_EQUAL_INT_MESSAGE(5, count(r, kReport, 33, 73), "after the second: every 10 minutes");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(12.5, longestGap(r, 31, 73));
}

static void test_live_again_a_day_after_the_crashes() {
  Scenario s = trip({{30, Bus::HvUp, 50, true, true, 0}}, 25 * 60);
  s.faults = {{20, Fault::Brownout}, {30, Fault::Panic}};
  const double t = s.phases.back().untilMin;
  s.phases.push_back({t + 20, Bus::HvUp, 50, true, true, 0});
  s.phases.push_back({t + 40, Bus::Asleep, 0, true, true, 0});
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(16, count(r, kReport, t, t + 20));
  TEST_ASSERT_EQUAL_UINT8(0, r.st.liveCrashes);
}

static void test_report_that_never_ends() {
  Scenario s = trip({{60, Bus::HvUp, 50, true, true, 0}});
  s.faults = {{20, Fault::PostHangs}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kDeadline), "the deadline cuts it short");
  TEST_ASSERT_EQUAL_UINT8(1, r.st.liveCrashes);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(1.3, longestGap(r, 63, 73), "followed again after its sleep");
}

static void test_long_drive_restarts_the_modem_now_and_then() {
  const Run r = play(trip({{200, Bus::HvUp, 90, true, true, 0}}));
  nothingBad(r);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(3, count(r, kModemOn, 11, 213));
  TEST_ASSERT_LESS_OR_EQUAL_INT(5, count(r, kModemOn, 11, 213));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(2.5, longestGap(r, 14.5, 213));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.5, longestPointGap(r, 13.5, 213));
  TEST_ASSERT_GREATER_THAN_FLOAT_MESSAGE(0.65, r.level, "the car feeds the box");
  TEST_ASSERT_LESS_THAN_FLOAT_MESSAGE(0.86, r.level, "without going far above the ceiling");
}

static void test_update_taken_on_the_road() {
  Scenario s = trip({{40, Bus::HvUp, 50, true, true, 0}});
  s.faults = {{16, Fault::NewFirmware}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(1, count(r, kInstalled));
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kConfirmed), "the new version confirms itself with its first report");
  TEST_ASSERT_EQUAL_INT(0, count(r, kRolledBack));
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, r.st.liveCrashes, "its restart is not a crash");
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.3, longestGap(r, 35, 53));
}

static void test_download_that_never_ends() {
  Scenario s = trip({{60, Bus::HvUp, 50, true, true, 0}});
  s.faults = {{25, Fault::DownloadHangs}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kDeadline), "the deadline cuts it short");
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, r.st.liveCrashes, "no fault of the reports");
}

static void test_long_download_that_fails() {
  Scenario s = trip({{45, Bus::HvUp, 50, true, true, 0}});            // on the road from 13 to 58 min
  s.faults = {{25, Fault::DownloadFails}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kModemOn, carOnAt(r), 58.6), "the car did not stand still: the same session after it");
  TEST_ASSERT_EQUAL_INT(1, count(r, kGpsOn, carOnAt(r), 58.6));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(7.5, longestGap(r, 24, 58));
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(1.3, longestGap(r, 41, 58), "followed every minute again");
  TEST_ASSERT_EQUAL_UINT8(0, r.st.liveCrashes);
}

static void test_update_out_of_coverage_goes_back() {
  Scenario s = trip({{40, Bus::HvUp, 50, false, true, 0}});
  s.pendingVerify = true;
  s.phases[0].lte = s.phases[1].lte = s.phases[2].lte = false;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(1, count(r, kRolledBack));
}
// Installed on the road, then out of coverage, the receiver cold: its rule still holds, a report or back at once.
static void test_update_on_the_road_without_network_goes_back() {
  Scenario s;
  s.phases = {{30, Bus::HvUp, 50, false, true, 0}, {35, Bus::Awake, 0, true, true, 0}, {60, Bus::Asleep, 0, true, true, 0}};
  s.pendingVerify = true;
  s.coldS = 600;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_GREATER_OR_EQUAL_INT_MESSAGE(1, count(r, kRolledBack, 0, 5), "not after a 20-minute search");
}

static void test_low_cell_ends_the_session() {
  Scenario s = trip({{60, Bus::HvUp, 50, true, true, 0}});
  s.level = 0.17;                                // under 3.45 V: the car charges it for 30 min first
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(0, count(r, kModemOn, 0, 12));
  TEST_ASSERT_GREATER_THAN_FLOAT(0.2, r.level);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(10, count(r, kReport, 13, 73));
}

static void test_parked_for_two_days() {
  Scenario s;
  s.phases = {{2880, Bus::Asleep, 0, true, true, 0}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(8, count(r, kReport));             // the first one, then every 6 h
  TEST_ASSERT_LESS_OR_EQUAL_INT(9, count(r, kReport));
  TEST_ASSERT_EQUAL_INT(count(r, kModemOn), count(r, kModemOff));
}

// The night of 21 to 22 December 2026, parked outside: the switch-ons after a long rest browned the board out. The one a
// minute later, the rail's capacitors still charged, should go through: the report is tried again then, not an hour later.
static void test_brown_out_after_a_long_rest_is_tried_again_a_minute_later() {
  Scenario s;
  s.phases = {{2880, Bus::Asleep, 0, true, true, 0}};
  s.railDropRestS = 15 * 60;
  s.topUpHelps = false;                          // the top-ups do not keep what that night lacked
  const Run r = play(s);
  nothingBad(r);
  int drops = 0;
  for (const Event& e : r.ev) {
    if (e.kind != kReset) continue;
    drops++;
    TEST_ASSERT_EQUAL_STRING("rail", e.what);
    const Event* next = firstReport(r, minutes(e.ms), Bus::Asleep);
    TEST_ASSERT_NOT_NULL(next);
    TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(minutes(e.ms) + 3, minutes(next->ms), "two minutes later, not an hour");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("rail_edge", next->rstStep, "where the reset stopped the switch-on");
    TEST_ASSERT_GREATER_OR_EQUAL_INT_MESSAGE(6 * 3600 - 60, next->rstRestS, "after hours of rest");
    TEST_ASSERT_LESS_OR_EQUAL_INT_MESSAGE(180, next->railRestS, "the retry's own switch-on: after a minute or two");
    TEST_ASSERT_GREATER_OR_EQUAL_INT(50, next->railRestS);
    TEST_ASSERT_EQUAL_INT(drops, next->retries);
    TEST_ASSERT_EQUAL_INT(0, next->retriesFailed);
  }
  TEST_ASSERT_EQUAL_INT_MESSAGE(7, drops, "at each report but the first");
  TEST_ASSERT_EQUAL_INT_MESSAGE(8, count(r, kReport), "the first one, then every 6 h, as without the brown-outs");
  TEST_ASSERT_EQUAL_INT(count(r, kModemOn), count(r, kModemOff));
  TEST_ASSERT_EQUAL_UINT8(0, r.st.cellFailStreak);
  TEST_ASSERT_EQUAL_UINT16(7, r.st.quickRetries);
  TEST_ASSERT_EQUAL_UINT16(0, r.st.quickRetriesFailed);
}

// The retry cut short in its turn: the back-off goes on (1 h, 2 h, 4 h, then every 6 h), with one retry after each
// attempt, and never the three resets in a row of the safe mode.
static void test_brown_out_again_at_the_retry_waits_for_the_back_off() {
  Scenario s;
  s.phases = {{24 * 60, Bus::Asleep, 0, true, true, 0}};
  s.railDropRestS = 50;                          // even a minute of rest is too long
  s.topUpHelps = false;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kReport), "the first one only");
  std::vector<double> at;                        // the attempts, each followed by its retry
  for (const Event& e : r.ev) {
    if (e.kind == kReset) at.push_back(minutes(e.ms));
  }
  TEST_ASSERT_EQUAL_INT_MESSAGE(10, static_cast<int>(at.size()), "five attempts in the day, each tried again once");
  TEST_ASSERT_FLOAT_WITHIN_MESSAGE(1.5, minutes(firstReport(r, 0, Bus::Asleep)->ms) + 361, at[0], "the heartbeat, 6 h on");
  const double backoffMin[] = {60, 120, 240, 360};   // counted from the retry
  for (size_t i = 0; i + 1 < at.size(); i += 2) {
    TEST_ASSERT_FLOAT_WITHIN_MESSAGE(0.4, 1.1, at[i + 1] - at[i], "tried again a minute later");
    if (i + 2 < at.size()) TEST_ASSERT_FLOAT_WITHIN_MESSAGE(1.0, backoffMin[i / 2] + 0.5, at[i + 2] - at[i + 1], "then the back-off");
  }
  for (const Event& e : r.ev) {
    TEST_ASSERT_FALSE_MESSAGE(e.kind == kSleep && e.value == SAFE_MODE_SLEEP_S, "no safe mode");
  }
  TEST_ASSERT_EQUAL_UINT16(5, r.st.quickRetries);
  TEST_ASSERT_EQUAL_UINT16(5, r.st.quickRetriesFailed);
  TEST_ASSERT_EQUAL_UINT8(5, r.st.cellFailStreak);
}

// The car started after a long stop: its first switch-on browns the board out. The next wake, a minute later, starts the
// GPS again, as before: no back-off while the car supplies us, so no retry of this kind to count either.
static void test_brown_out_when_the_car_starts() {
  Scenario s;
  s.phases = {{120, Bus::Asleep, 0, true, true, 0}, {150, Bus::HvUp, 50, true, true, 0},
              {155, Bus::Awake, 0, true, true, 0}, {200, Bus::Asleep, 0, true, true, 0}};
  s.railDropRestS = 15 * 60;
  s.topUpHelps = false;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(1, count(r, kReset, 120, 122));
  const Event* first = firstReport(r, 120, Bus::HvUp);
  TEST_ASSERT_NOT_NULL(first);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT_MESSAGE(123.5, minutes(first->ms), "a minute late");
  TEST_ASSERT_EQUAL_STRING("rail_edge", first->rstStep);
  TEST_ASSERT_EQUAL_INT(0, first->retries);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(1.3, longestGap(r, minutes(first->ms), 150));
  TEST_ASSERT_EQUAL_UINT8(0, r.st.cellFailStreak);
}

// The same night, if what the switch-ons lacked was the charge of the rail's capacitors: topped up at every wake, they
// never go long without it, and nothing browns out at all.
static void test_top_ups_keep_the_switch_ons_from_browning_out() {
  Scenario s;
  s.phases = {{2880, Bus::Asleep, 0, true, true, 0}};
  s.railDropRestS = 15 * 60;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(0, count(r, kReset));
  TEST_ASSERT_EQUAL_INT(8, count(r, kReport));
  TEST_ASSERT_INT_WITHIN_MESSAGE(3, count(r, kSleep), r.topUps, "one a wake, the rail being off");
  TEST_ASSERT_EQUAL_UINT16(0, r.st.quickRetries);
  for (const Event& e : r.ev) {
    if (e.kind == kReport && minutes(e.ms) > 60) TEST_ASSERT_GREATER_OR_EQUAL_INT(6 * 3600 - 120, e.railRestS);
  }
}

// Should a top-up brown the board out, they stop until a switch-on gets through: one reset at most per report, never one
// a minute.
static void test_top_up_that_browns_out_pauses_them() {
  Scenario s;
  s.phases = {{2880, Bus::Asleep, 0, true, true, 0}};
  s.topUpDropRestS = 30;                         // a minute between two wakes is too long: every top-up browns out
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT_MESSAGE(8, count(r, kReport), "the reports as without the top-ups");
  std::vector<double> drops;
  for (const Event& e : r.ev) {
    if (e.kind == kReset) {
      TEST_ASSERT_EQUAL_STRING("topup", e.what);
      drops.push_back(minutes(e.ms));
    }
  }
  TEST_ASSERT_LESS_OR_EQUAL_INT(count(r, kReport) + 1, static_cast<int>(drops.size()));
  TEST_ASSERT_GREATER_OR_EQUAL_INT(count(r, kReport), static_cast<int>(drops.size()));
  for (size_t i = 0; i + 1 < drops.size(); i++) {
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, count(r, kReport, drops[i], drops[i + 1]), "a switch-on that got through in between");
  }
  for (const Event& e : r.ev) {
    if (e.kind == kReport && minutes(e.ms) > 60) TEST_ASSERT_EQUAL_STRING("topup", e.rstStep);
  }
}

// The cell low: neither switch-ons nor top-ups (the rescue charge brings it back over 3.45 V in 50 minutes).
// A top-up that browns the board out leaves the rail off: the rail's rest goes on (6 h at the next report, not 3).
static void test_top_up_cut_short_keeps_the_rest_of_the_rail() {
  Scenario s;
  s.phases = {{8 * 60, Bus::Asleep, 0, true, true, 0}};
  s.topUpDropAtMin = 3 * 60;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(1, count(r, kReset));
  const Event* next = firstReport(r, 3 * 60, Bus::Asleep);
  TEST_ASSERT_NOT_NULL(next);
  TEST_ASSERT_EQUAL_STRING("topup", next->rstStep);
  TEST_ASSERT_GREATER_OR_EQUAL_INT_MESSAGE(6 * 3600 - 600, next->railRestS, "the rail's rest since the last report");
}

static void test_no_top_up_with_the_cell_low() {
  Scenario s;
  s.phases = {{45, Bus::Asleep, 0, true, true, 0}};
  s.level = 0.12;
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(0, count(r, kGpsOn));
  TEST_ASSERT_EQUAL_INT(0, r.topUps);
}

// A brown-out with the modem on, the rail up and charged for seconds: not the switch-on's. Tried again a minute later,
// the modem would most likely be cut again, mid-way: the back-off.
static void test_brown_out_with_the_modem_on_waits_for_the_back_off() {
  Scenario s;
  s.phases = {{8 * 60, Bus::Asleep, 0, true, true, 0}};
  double modemAt = 0;                            // the modem of the heartbeat report, 6 h after the first one
  for (const Event& e : play(s).ev) {
    if (e.kind == kModemOn && minutes(e.ms) > 5 * 60) {
      modemAt = minutes(e.ms);
      break;
    }
  }
  TEST_ASSERT_GREATER_THAN_FLOAT(5 * 60, modemAt);
  s.faults = {{modemAt + 0.4, Fault::Brownout}};   // 24 s on: it answers
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(1, count(r, kReset));
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, count(r, kReport, modemAt, modemAt + 58), "the back-off: an hour");
  const Event* next = firstReport(r, modemAt, Bus::Asleep);
  TEST_ASSERT_NOT_NULL(next);
  TEST_ASSERT_LESS_OR_EQUAL_FLOAT(modemAt + 63, minutes(next->ms));
  TEST_ASSERT_EQUAL_STRING("modem_on", next->rstStep);
  TEST_ASSERT_EQUAL_INT(0, next->retries);
  TEST_ASSERT_EQUAL_UINT16(0, r.st.quickRetries);
}

// A brown-out cuts a report short at the switch-on, and the boot right after it crashes: the retry is dropped, the
// back-off holds. Done there, seconds after the brown-out, another one would be the third reset in a row: safe mode.
static void test_crash_right_after_a_brown_out_drops_the_retry() {
  Scenario s;
  s.phases = {{180, Bus::Asleep, 0, true, true, 0}};
  s.railDropRestS = 3;                           // every switch-on after 3 s of rest browns the board out
  s.topUpHelps = false;
  double dropAt = 0;
  for (const Event& e : play(s).ev) {
    if (e.kind == kReset) {
      dropAt = minutes(e.ms);
      break;
    }
  }
  TEST_ASSERT_GREATER_THAN_FLOAT(0, dropAt);
  s.faults = {{dropAt + 0.5 / 60, Fault::Panic}};   // in the boot right after it
  const Run r = play(s);
  nothingBad(r);
  std::vector<const Event*> resets;
  for (const Event& e : r.ev) if (e.kind == kReset || e.kind == kSleep) resets.push_back(&e);
  TEST_ASSERT_GREATER_OR_EQUAL_INT(3, static_cast<int>(resets.size()));
  TEST_ASSERT_EQUAL_INT(kReset, resets[0]->kind);
  TEST_ASSERT_EQUAL_INT(ESP_RST_BROWNOUT, resets[0]->value);
  TEST_ASSERT_EQUAL_INT_MESSAGE(kReset, resets[1]->kind, "the panic: in the boot right after the brown-out");
  TEST_ASSERT_EQUAL_INT(ESP_RST_PANIC, resets[1]->value);
  TEST_ASSERT_EQUAL_INT_MESSAGE(kSleep, resets[2]->kind, "then a plain sleep: no retry");
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, count(r, kGpsOn, dropAt + 0.01, dropAt + 50), "the back-off: an hour");
  for (const Event& e : r.ev) {
    if (e.kind == kSleep) TEST_ASSERT_NOT_EQUAL_MESSAGE(SAFE_MODE_SLEEP_S, e.value, "never the safe mode");
  }
}

// The night's brown-outs, the ESP32's clock starting again from 0 at each of them (RTC memory kept): the same retries,
// and the rests the reports give stay right.
static void test_brown_outs_that_restart_the_clock() {
  Scenario s;
  s.phases = {{2880, Bus::Asleep, 0, true, true, 0}};
  s.railDropRestS = 15 * 60;
  s.topUpHelps = false;
  s.clockRestarts = true;
  const Run r = play(s);
  nothingBad(r);
  int drops = 0;
  for (const Event& e : r.ev) {
    if (e.kind != kReset) continue;
    drops++;
    const Event* next = firstReport(r, minutes(e.ms), Bus::Asleep);
    TEST_ASSERT_NOT_NULL(next);
    TEST_ASSERT_LESS_OR_EQUAL_FLOAT(minutes(e.ms) + 3, minutes(next->ms));
    TEST_ASSERT_EQUAL_STRING("rail_edge", next->rstStep);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(6 * 3600 - 60, next->rstRestS);
    TEST_ASSERT_LESS_OR_EQUAL_INT(180, next->railRestS);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(50, next->railRestS);
  }
  TEST_ASSERT_EQUAL_INT(7, drops);
  TEST_ASSERT_EQUAL_INT(8, count(r, kReport));
  TEST_ASSERT_EQUAL_UINT16(7, r.st.quickRetries);
}

// A brown-out with the rail off that starts the clock again from 0: how long the rail has been off is lost with it. The
// next report says so (null), instead of counting from the brown-out (3 h instead of 6).
static void test_clock_restarted_with_the_rail_off_leaves_its_rest_unknown() {
  Scenario s;
  s.phases = {{8 * 60, Bus::Asleep, 0, true, true, 0}};
  s.clockRestarts = true;
  s.faults = {{3 * 60, Fault::Brownout}};        // between two reports
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(1, count(r, kReset));
  const Event* next = firstReport(r, 3 * 60, Bus::Asleep);
  TEST_ASSERT_NOT_NULL(next);
  TEST_ASSERT_EQUAL_STRING("off", next->rstStep);
  TEST_ASSERT_EQUAL_INT_MESSAGE(-1, next->railRestS, "unknown, not counted from the brown-out");
}

// A panic in the middle of a report is no brown-out: no retry, the back-off holds.
static void test_panic_during_a_report_is_not_tried_again() {
  Scenario s;
  s.phases = {{8 * 60, Bus::Asleep, 0, true, true, 0}};
  double gpsAt = 0;                              // the GPS window of the heartbeat report, 6 h after the first one
  for (const Event& e : play(s).ev) {
    if (e.kind == kGpsOn && minutes(e.ms) > 5 * 60) {
      gpsAt = minutes(e.ms);
      break;
    }
  }
  TEST_ASSERT_GREATER_THAN_FLOAT(5 * 60, gpsAt);
  s.faults = {{gpsAt + 0.05, Fault::Panic}};
  const Run r = play(s);
  nothingBad(r);
  TEST_ASSERT_EQUAL_INT(1, count(r, kReset));
  TEST_ASSERT_EQUAL_INT_MESSAGE(0, count(r, kReport, gpsAt, gpsAt + 58), "the back-off: an hour");
  TEST_ASSERT_EQUAL_INT(1, count(r, kReport, gpsAt + 58, gpsAt + 63));
  TEST_ASSERT_EQUAL_UINT16(0, r.st.quickRetries);
}

void setUp() {}
void tearDown() {}

int main() {
  const char* v = getenv("SIM_LOG");
  s_verbose = v != nullptr ? atoi(v) : 0;
  W = static_cast<World*>(mmap(nullptr, sizeof(World), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  if (W == MAP_FAILED) return 1;
  UNITY_BEGIN();
  RUN_TEST(test_trip_followed_every_minute);
  RUN_TEST(test_red_lights_and_a_short_dead_zone);
  RUN_TEST(test_poor_coverage);
  RUN_TEST(test_switched_off_where_the_network_is_missing);
  RUN_TEST(test_switched_off_when_the_modem_hangs);
  RUN_TEST(test_switched_off_when_the_report_fails);
  RUN_TEST(test_long_dead_zone);
  RUN_TEST(test_first_position_after_a_long_stop);
  RUN_TEST(test_long_search_without_network);
  RUN_TEST(test_no_sky_at_all);
  RUN_TEST(test_receiver_that_hangs_while_it_searches);
  RUN_TEST(test_resets_while_charging_are_no_live_crashes);
  RUN_TEST(test_reset_in_a_long_search_counts);
  RUN_TEST(test_no_long_search_after_two_live_crashes);
  RUN_TEST(test_charging_keeps_its_slow_pace);
  RUN_TEST(test_charging_under_a_roof_is_no_trip);
  RUN_TEST(test_a_stop_with_the_car_on);
  RUN_TEST(test_modem_that_stops_answering);
  RUN_TEST(test_crashes_bring_the_old_pace_back);
  RUN_TEST(test_live_again_a_day_after_the_crashes);
  RUN_TEST(test_report_that_never_ends);
  RUN_TEST(test_long_drive_restarts_the_modem_now_and_then);
  RUN_TEST(test_update_taken_on_the_road);
  RUN_TEST(test_download_that_never_ends);
  RUN_TEST(test_long_download_that_fails);
  RUN_TEST(test_update_out_of_coverage_goes_back);
  RUN_TEST(test_update_on_the_road_without_network_goes_back);
  RUN_TEST(test_low_cell_ends_the_session);
  RUN_TEST(test_parked_for_two_days);
  RUN_TEST(test_brown_out_after_a_long_rest_is_tried_again_a_minute_later);
  RUN_TEST(test_brown_out_again_at_the_retry_waits_for_the_back_off);
  RUN_TEST(test_brown_out_when_the_car_starts);
  RUN_TEST(test_panic_during_a_report_is_not_tried_again);
  RUN_TEST(test_brown_out_with_the_modem_on_waits_for_the_back_off);
  RUN_TEST(test_crash_right_after_a_brown_out_drops_the_retry);
  RUN_TEST(test_brown_outs_that_restart_the_clock);
  RUN_TEST(test_clock_restarted_with_the_rail_off_leaves_its_rest_unknown);
  RUN_TEST(test_top_ups_keep_the_switch_ons_from_browning_out);
  RUN_TEST(test_top_up_that_browns_out_pauses_them);
  RUN_TEST(test_no_top_up_with_the_cell_low);
  RUN_TEST(test_top_up_cut_short_keeps_the_rest_of_the_rail);
  return UNITY_END();
}
