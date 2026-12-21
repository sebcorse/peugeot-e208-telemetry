// Diagnostic build (env t-a7670g-diag, docs/modem-soft-start.md): does the ESP32 brown out when the modem rail
// comes on, on the 18650 alone? Pure part, tested on the host: the trial records kept in RTC memory, the schedule
// of the trials, and their encoding for the report ("dg").
//
// The mechanism, from the V1.4 schematic: IO12 connects the modem's 169 uF, discharged after a long off, at once
// (Q8 driven hard) to the rail that also feeds the ESP32's 3.3 V regulator. Each trial is a whole 4G session with
// a breadcrumb before every step, kept in RTC memory: after a reset it says where the session was cut. What a
// schedule can vary:
//   - how long the rail stayed off, as its capacitors discharge: nothing after 1 or 2 min, a brown-out at every
//     switch-on after 10 min;
//   - the way it is switched on (Variant below);
//   - the brown-out threshold during the switch-on (bodLevel): the detector is the one fast sensor on the ESP32's
//     own supply. A trip at level L says that the dip went below that level, one that does not says it stayed
//     above. The modem has not started then: such a trip is harmless, and no retry follows it.
//
// Results on one board, on the 18650 alone after 10 min off: plain switch-on (kAway), 11 brown-outs out of 11,
// all at the switch-on, before the GPS even ran; kPulses, 37 passes out of 37; kRamp, done in full, moves almost
// no charge (the 18650 loses 8 mV) and browns out at the final edge, 2 out of 2. A retry right after a brown-out
// goes through: the failed switch-on has charged the capacitors. Our buck cannot help as wired (kBuck): it feeds
// the charger's input (SOLAR_IN), never the board's own supply.
//
// The schedule below is the one that validated the production soft start: kPulses alone, every trial after
// 10 min off. The other variants stay available for another board: put them in kSchedule.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace diagcore {

// Steps of a 4G session, in order. The record keeps the last one begun: after a reset it says where.
enum Step : uint8_t {
  kNone = 0,
  kUart = 1,        // modem UART opened
  kRailOn = 2,      // IO12 edge and the fast sampling window
  kRailSettle = 3,  // MODEM_RAIL_SETTLE_MS after it
  kPwrkey = 4,      // PWRKEY pressed: from here on the modem may be running
  kBoot = 5,        // waiting for its first AT answer
  kSim = 6,
  kSetup = 7,       // LTE only, APN
  kRegister = 8,
  kPdp = 9,
  kHttps = 10,      // webhook POST
  kOta = 11,        // manifest and download (4G)
  kPowerOff = 12,   // AT+CPOF and its settle time
  kRailOff = 13,    // IO12 low
  kGpsSearch = 14,  // variant kAway: position search on the rail just switched on, modem still off (no
                    // PWRKEY). Numbered last so that the values above keep their meaning; it comes after
                    // RAILSETTLE and before UART, and counts neither as a modem step nor in `reached`.
};

// How the rail is switched on.
enum Variant : uint8_t {
  kBase = 0,        // plain edge: IO12 up, CPU at 240 MHz
  kRetry = 1,       // kBase, at once after an abnormal reset in the previous trial (rail barely off)
  kSleep = 2,       // not implemented: a light sleep would begin after the edge, once the inrush is over
  kBuck = 3,        // our buck on just before the edge, then off: modem on the cell
  kSlow = 4,        // CPU at 80 MHz around the switch-on
  kAway = 5,        // the away cycle at home: IO12 up for the GPS window (the switch-on, measured there),
                    // position search up to GPS_FIX_TIMEOUT_MS, GPS to Standby, then the 4G session on the
                    // rail left on (no second edge), as publishCell() does away from home
  kRamp = 6,        // kAway, its switch-on preceded by the shortest IO12 pulses (one RMT tick, 12.5 ns) at a
                    // period shrinking from DIAG_RAMP_T0_US to DIAG_RAMP_T1_US over DIAG_RAMP_MS: each one moves
                    // the gate a fraction of a volt, it relaxes in between (R13 and the gates, ~130 us), so it
                    // settles lower as the period shrinks and Q8/Q11 cross their threshold gradually
  kPulses = 7,      // kAway, its switch-on preceded by LilyGO issue #61's pulses (IO12 up for 2, 5, 10, 20 and
                    // 20 us, rail::kGapMs apart): the production soft start
};

// The variants that run the away cycle (GPS window first, its switch-on the measured one).
inline bool awayCycle(uint8_t v) { return v == kAway || v == kRamp || v == kPulses; }

enum Outcome : uint8_t {
  kOpen = 0,        // in progress (or cut by a reset not seen yet)
  kOk = 1,          // report sent
  kFailed = 2,      // session failed at `step`, without a reset
  kBrownout = 3,    // brown-out reset during `step`
  kCrash = 4,       // panic or watchdog reset during `step`
  kDeadline = 5,    // the cycle deadline's emergency sleep
  kRestart = 6,     // software restart
  kReset = 7,       // any other reset
};

constexpr uint8_t kRecs = 24;        // ring of the latest trials, in RTC memory
constexpr uint8_t kReportRecs = 16;  // sent with each report

struct TrialRec {
  uint16_t seq;          // 1, 2, ... (0: empty slot)
  uint8_t  variant;      // Variant
  uint8_t  bodLevel;     // brown-out threshold at the switch-on: 0 = 2.43 V (build default) ... 7 = 2.80 V
  uint32_t offS;         // seconds the rail had been off before the switch-on (0xFFFFFFFF: unknown)
  uint32_t at;           // time() at the start, low 32 bits
  uint8_t  step;         // last step begun (Step)
  uint8_t  outcome;      // Outcome
  int8_t   csq;          // 99: unknown
  uint8_t  reached;      // furthest step of the session itself (before POWEROFF): where a clean failure stopped
  uint16_t vIdle;        // 18650, mV, before the switch-on
  uint16_t vRailMin;     // lowest in the fast window after the IO12 edge (0: none)
  uint16_t railMinUs;    // when, in microseconds after the edge (capped at 65535)
  uint16_t railSamples;  // samples taken in that window
  uint16_t vSwitchMin;   // variant kBuck: lowest after the buck went off (board back on the cell)
  uint16_t vSettle;      // lowest per phase, slow sampling (0: phase not reached)
  uint16_t vBoot;        // PWRKEY and boot
  uint16_t vReg;         // SIM, setup, registration
  uint16_t vPdp;
  uint16_t vHttps;       // POST, manifest, download
  uint16_t cbcMv;        // the modem's own supply reading (AT+CBC), 0: unknown
  int16_t  http;         // webhook answer, 0: none
  uint16_t upDs;         // power-on to PDP, tenths of a second (0: not reached)
  uint16_t vGps;         // variant kAway: lowest during the position search, slow sampling (0: not reached)
  int16_t  gpsDs;        // variant kAway: search time, tenths of a second; > 0 with a fix, < 0 without, 0: none
  uint16_t rampProg;     // kRamp: tenths of a ms into the ramp at the last breadcrumb; kPulses: last pulse begun
  uint16_t vRampMin;     // lowest 18650 reading during the ramp or the pulses (0: none)
  uint16_t rampMinProg;  // rampProg at that lowest
  uint16_t rampEnd;      // kRamp: tenths of a ms the whole ramp took; kPulses: 6 once the 5 pulses are done;
                         // 0: not finished (a reset cut it); kRampNoRmt, kRampTimeout: see below
  uint16_t pad1;
};

constexpr uint16_t kRampNoRmt = 0xFFFF;    // the RMT could not start: plain switch-on instead
constexpr uint16_t kRampTimeout = 0xFFFE;  // the RMT did not finish in time: stopped, then plain switch-on

struct Ring {
  uint32_t magic;
  uint32_t size;
  int64_t  railOffAt;    // time() when the rail last went off (0: unknown)
  uint16_t nextSeq;
  uint8_t  head;         // next slot written
  uint8_t  count;        // valid records
  uint8_t  schedIdx;     // next schedule slot
  uint8_t  trialsDone;
  uint8_t  modemCuts;    // abnormal resets with the modem started (step PWRKEY to POWEROFF)
  uint8_t  open;         // 1: rec[cur] in progress
  uint8_t  cur;
  uint8_t  retryDue;     // one immediate retry after an abnormal reset in a trial
  uint8_t  railOn;       // the rail as last driven
  uint8_t  sleepFirst;   // the retry failed too: sleep before the next trial
  TrialRec rec[kRecs];
};

constexpr uint32_t kMagic = 0xD1A60312u;

// FNV-1a, at compile time: the firmware keys its ring on kMagic ^ fnv1a(FW_VERSION), so that the next
// diagnostic version starts a fresh campaign instead of inheriting this one's counters (the ring
// survives updates, and a production version in between leaves it alone).
constexpr uint32_t fnv1a(const char* s, uint32_t h = 2166136261u) {
  return *s ? fnv1a(s + 1, (h ^ static_cast<uint8_t>(*s)) * 16777619u) : h;
}

struct Slot {
  uint16_t offS;         // deep sleep before this trial, seconds (the rail off meanwhile)
  uint8_t  variant;
  uint8_t  bodLevel;     // threshold at the switch-on: 0 = 2.43 V (production) ... 7 = 2.80 V
};

// The schedule, repeated: every trial is LilyGO issue #61's pulses after 10 min off (where the plain switch-on
// browns out every time). Production threshold only. A failure is followed at once by a retry without the GPS
// window (the rail barely off, plain switch-on), which also carries the records out.
constexpr Slot kSchedule[] = {
    {600, kPulses, 0},
};
constexpr uint8_t kScheduleLen = sizeof(kSchedule) / sizeof(kSchedule[0]);

inline const Slot& slotAt(uint8_t idx) { return kSchedule[idx % kScheduleLen]; }

// Variant kRamp: the pulse periods form a geometric series from t0Us down to t1Us whose sum is about
// totalUs (ratio r = 1 - (t0 - t1) / total); the period then shrinks linearly with time (rampPeriodAt).
// With a step of dV per pulse and the gate relaxing with tau between pulses, the gate settles near
// dV / (1 - exp(-T / tau)) below the source: the shrinking period lowers it gradually.
struct Ramp {
  float t;    // next period, us
  float r;    // from one period to the next
  float t1;   // last period
};

inline Ramp rampInit(float t0Us, float t1Us, float totalUs) {
  Ramp g{t0Us, 0.5f, t1Us};
  if (t0Us > t1Us && t1Us > 0.0f && totalUs > t0Us) {
    const float r = 1.0f - (t0Us - t1Us) / totalUs;
    if (r > 0.5f) g.r = r;
  }
  return g;
}

// The next period (us); false once the ramp is over.
inline bool rampNext(Ramp& g, float& periodUs) {
  if (!(g.t >= g.t1)) return false;
  periodUs = g.t;
  g.t *= g.r;
  return true;
}

// The period being sent elapsedUs into the ramp (for the report).
inline float rampPeriodAt(float t0Us, float t1Us, float totalUs, float elapsedUs) {
  if (totalUs <= 0.0f || elapsedUs >= totalUs) return t1Us;
  if (elapsedUs <= 0.0f) return t0Us;
  return t0Us - (t0Us - t1Us) * elapsedUs / totalUs;
}

// One RMT item per pulse at 80 MHz (12.5 ns ticks): one tick high, the rest of the period low (15 bits).
inline uint16_t rampLowTicks(float periodUs) {
  const float ticks = periodUs * 80.0f - 1.0f;
  if (!(ticks >= 1.0f)) return 1;
  if (ticks >= 32767.0f) return 32767;
  return static_cast<uint16_t>(ticks + 0.5f);
}

// Breadcrumb unit of kRamp: tenths of a millisecond, short of the two markers.
inline uint16_t rampProgDs(int64_t elapsedUs) {
  if (elapsedUs <= 0) return 0;
  const int64_t ds = elapsedUs / 100;
  return ds >= kRampTimeout ? static_cast<uint16_t>(kRampTimeout - 1) : static_cast<uint16_t>(ds);
}

// From PWRKEY until the modem is switched off, a reset cuts its supply while it may run (SIMCom: may
// damage its flash).
inline bool modemStarted(uint8_t step) { return step >= kPwrkey && step < kRailOff; }

// esp_reset_reason_t values (ESP-IDF 4.4), so that this header needs no ESP-IDF include.
constexpr int kRstSw = 3, kRstPanic = 4, kRstIntWdt = 5, kRstTaskWdt = 6, kRstWdt = 7, kRstDeepSleep = 8,
              kRstBrownout = 9;

inline bool abnormalReset(int reason) {
  return reason == kRstBrownout || reason == kRstPanic || reason == kRstIntWdt || reason == kRstTaskWdt ||
         reason == kRstWdt;
}

// A record still open at boot was cut by this reset.
inline Outcome outcomeForReset(int reason) {
  switch (reason) {
    case kRstBrownout: return kBrownout;
    case kRstPanic:
    case kRstIntWdt:
    case kRstTaskWdt:
    case kRstWdt: return kCrash;
    case kRstDeepSleep: return kDeadline;
    case kRstSw: return kRestart;
    default: return kReset;
  }
}

inline void ringInit(Ring& r, uint32_t magic = kMagic) {
  uint8_t* p = reinterpret_cast<uint8_t*>(&r);
  for (size_t i = 0; i < sizeof(Ring); ++i) p[i] = 0;
  r.magic = magic;
  r.size = sizeof(Ring);
  r.nextSeq = 1;
}

// The indexes are checked too: an out-of-range one would address past the end of RTC slow memory.
inline bool ringValid(const Ring& r, uint32_t magic = kMagic) {
  return r.magic == magic && r.size == sizeof(Ring) && r.head < kRecs && r.cur < kRecs && r.count <= kRecs;
}

// A brown-out at a raised threshold during the switch-on (the step stays RAILON through the fast window,
// the buck variant's hand-back to the cell included): the margin measured, not a failure.
inline bool expectedTrip(const TrialRec& t, int reason) {
  return reason == kRstBrownout && t.bodLevel > 0 && t.step == kRailOn;
}

// At boot: closes the record a reset left open, counts a cut of the running modem, and sets what comes
// next. After an expected trip, or after a retry that failed as well, the schedule's sleep comes first
// (the next trial keeps its off time); after any other abnormal reset, one retry at once.
inline void closeOnReset(Ring& r, int reason) {
  if (!r.open) return;
  TrialRec& t = r.rec[r.cur];
  r.open = 0;
  t.outcome = outcomeForReset(reason);
  if (!abnormalReset(reason)) return;
  if (modemStarted(t.step)) r.modemCuts++;
  if (expectedTrip(t, reason) || t.variant == kRetry) r.sleepFirst = 1;
  else r.retryDue = 1;
}

// Opens a new record in the next slot (the oldest one is overwritten when the ring is full).
inline TrialRec& ringOpen(Ring& r) {
  r.cur = r.head;
  r.head = static_cast<uint8_t>((r.head + 1) % kRecs);
  if (r.count < kRecs) r.count++;
  TrialRec& t = r.rec[r.cur];
  uint8_t* p = reinterpret_cast<uint8_t*>(&t);
  for (size_t i = 0; i < sizeof(TrialRec); ++i) p[i] = 0;
  t.seq = r.nextSeq++;
  if (r.nextSeq == 0) r.nextSeq = 1;
  t.csq = 99;
  t.offS = 0xFFFFFFFFu;
  t.outcome = kOpen;
  r.open = 1;
  return t;
}

// Record of index i among the valid ones, oldest first.
inline const TrialRec& ringAt(const Ring& r, uint8_t i) {
  const uint8_t oldest = static_cast<uint8_t>((r.head + kRecs - r.count) % kRecs);
  return r.rec[(oldest + i) % kRecs];
}

// "dg":{"v":3,"done":N,"cuts":M,"left":L,"r":[[...],...]} with the latest maxRecs records, oldest first.
// Each record: [seq,variant,level,off_s,step,reached,outcome,csq,v_idle,v_rail_min,rail_min_us,
// rail_samples,v_switch_min,v_settle,v_boot,v_reg,v_pdp,v_https,cbc_mv,http,up_ds,v_gps,gps_ds,
// ramp_prog,v_ramp_min,ramp_min_prog,ramp_end,at]. A new field goes before `at`, which stays last, with a new
// "v" (tools/diag_report.py reads them all). Returns the length written, 0 if it does not fit (nothing usable
// then).
inline size_t encode(const Ring& r, uint8_t trialsLeft, char* out, size_t cap, uint8_t maxRecs) {
  if (cap == 0) return 0;
  size_t len = 0;
  auto put = [&](int w) -> bool {
    if (w < 0 || static_cast<size_t>(w) >= cap - len) return false;
    len += static_cast<size_t>(w);
    return true;
  };
  if (!put(snprintf(out, cap, "\"dg\":{\"v\":3,\"done\":%u,\"cuts\":%u,\"left\":%u,\"r\":[",
                    static_cast<unsigned>(r.trialsDone), static_cast<unsigned>(r.modemCuts),
                    static_cast<unsigned>(trialsLeft)))) {
    out[0] = '\0';
    return 0;
  }
  const uint8_t n = r.count < maxRecs ? r.count : maxRecs;
  for (uint8_t i = 0; i < n; ++i) {
    const TrialRec& t = ringAt(r, static_cast<uint8_t>(r.count - n + i));
    const long off = t.offS == 0xFFFFFFFFu ? -1L : static_cast<long>(t.offS);
    if (!put(snprintf(out + len, cap - len,
                      "%s[%u,%u,%u,%ld,%u,%u,%u,%d,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d,%u,%u,%d,%u,%u,%u,%u,%lu]",
                      i ? "," : "",
                      static_cast<unsigned>(t.seq), static_cast<unsigned>(t.variant),
                      static_cast<unsigned>(t.bodLevel), off, static_cast<unsigned>(t.step),
                      static_cast<unsigned>(t.reached), static_cast<unsigned>(t.outcome), static_cast<int>(t.csq), static_cast<unsigned>(t.vIdle),
                      static_cast<unsigned>(t.vRailMin), static_cast<unsigned>(t.railMinUs),
                      static_cast<unsigned>(t.railSamples), static_cast<unsigned>(t.vSwitchMin),
                      static_cast<unsigned>(t.vSettle), static_cast<unsigned>(t.vBoot),
                      static_cast<unsigned>(t.vReg), static_cast<unsigned>(t.vPdp),
                      static_cast<unsigned>(t.vHttps), static_cast<unsigned>(t.cbcMv), static_cast<int>(t.http),
                      static_cast<unsigned>(t.upDs), static_cast<unsigned>(t.vGps), static_cast<int>(t.gpsDs),
                      static_cast<unsigned>(t.rampProg), static_cast<unsigned>(t.vRampMin),
                      static_cast<unsigned>(t.rampMinProg), static_cast<unsigned>(t.rampEnd),
                      static_cast<unsigned long>(t.at)))) {
      out[0] = '\0';
      return 0;
    }
  }
  if (!put(snprintf(out + len, cap - len, "]}"))) {
    out[0] = '\0';
    return 0;
  }
  return len;
}

// As many of the latest records as fit in cap (maxRecs at most): the report then always carries the most
// recent trials, even beside a long GPS trace. 0 if not even the header fits.
inline size_t encodeFit(const Ring& r, uint8_t trialsLeft, char* out, size_t cap, uint8_t maxRecs) {
  for (int k = maxRecs; k >= 0; --k) {
    const size_t n = encode(r, trialsLeft, out, cap, static_cast<uint8_t>(k));
    if (n > 0) return n;
  }
  return 0;
}

// Worst case of one record in encode(): 28 numbers at their widest, commas, brackets.
constexpr size_t kRecMaxChars = 174;   // 171 counted
constexpr size_t kHeaderMaxChars = 52;

// Parses "+CBC: 3.749V" (A76XX AT manual 11.2.10) out of a response: mV, 0 if absent or implausible.
inline uint16_t parseCbcMv(const char* s) {
  if (s == nullptr) return 0;
  const char* p = s;
  for (; *p != '\0'; ++p) {
    if (p[0] == '+' && p[1] == 'C' && p[2] == 'B' && p[3] == 'C' && p[4] == ':') break;
  }
  if (*p == '\0') return 0;
  p += 5;
  while (*p == ' ') ++p;
  unsigned whole = 0, frac = 0, fracDigits = 0;
  bool any = false;
  for (; *p >= '0' && *p <= '9'; ++p) { whole = whole * 10 + static_cast<unsigned>(*p - '0'); any = true; }
  if (*p == '.') {
    for (++p; *p >= '0' && *p <= '9' && fracDigits < 3; ++p, ++fracDigits) {
      frac = frac * 10 + static_cast<unsigned>(*p - '0');
    }
  }
  if (!any) return 0;
  while (fracDigits < 3) { frac *= 10; ++fracDigits; }
  const unsigned mv = whole * 1000 + frac;
  return (mv >= 2000 && mv <= 5000) ? static_cast<uint16_t>(mv) : 0;
}

}  // namespace diagcore
