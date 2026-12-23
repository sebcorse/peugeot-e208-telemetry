// Diagnostic build: see diag_lte.h and lib/telemetry_core/diag_core.h.
#include "diag_lte.h"

#if DIAG_LTE

#include <Arduino.h>
#include <driver/adc.h>
#include <driver/rmt.h>
#include <esp_adc_cal.h>
#include <esp_heap_caps.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <soc/gpio_struct.h>
#include <soc/rtc_cntl_reg.h>
#include <string.h>
#include <time.h>

#include "board.h"
#include "log.h"
#include "ota.h"
#include "power.h"
#include "rail.h"
#include "switch_on.h"

namespace diag {

using namespace diagcore;

// RTC slow memory: the linker places .rtc_noinit (g_st, then ESP-IDF's RTC clock) and .rtc.force_slow
// (the GPS trace) from 0x50000200 to 0x50000600 (firmware.map); the segment ends at
// 0x50002000 and nothing else uses it (no ULP program, no bootloader reserve). The ring sits at a fixed
// address above them, reached through a pointer only: no section changes, so every address of the
// production firmware stays where it was, and going back to it finds its memory as it left it. Like
// g_st, this memory survives deep sleep and every reset but a power loss (the magic then restarts it).
static constexpr uintptr_t kRingAddr = 0x50001000u;
static_assert(sizeof(Ring) <= 0x0F00, "the diagnostic ring must end before the RTC slow memory does");
static Ring& ring() { return *reinterpret_cast<Ring*>(kRingAddr); }
// One campaign per version: a later diagnostic version starts afresh (see diagcore::fnv1a).
static constexpr uint32_t kRingMagic = kMagic ^ fnv1a(FW_VERSION);
static bool valid(const Ring& r) { return ringValid(r, kRingMagic); }

static bool s_trial = false;                 // this wake opened a trial
static bool s_edgeDone = false;              // variant kAway: the switch-on was measured at the GPS window
static volatile uint8_t s_step = kNone;      // read by the sampling task
static volatile bool s_monRun = false;
static TaskHandle_t s_monTask = nullptr;

// ------------------------------------------------------------------ 18650 sampling (GPIO35 = ADC1 CH7)
// The board's /2 divider (2 x 100 k) has 10 nF on the ADC pin (C57): the reading is smoothed with a
// 0.5 ms time constant. A dip of tens of microseconds shows much attenuated; its area remains.
static esp_adc_cal_characteristics_t s_adc;
static bool s_adcReady = false;

static void adcInit() {
  if (s_adcReady) return;
  adc1_config_width(ADC_WIDTH_BIT_12);
  adc1_config_channel_atten(ADC1_CHANNEL_7, ADC_ATTEN_DB_12);   // the former 11 dB
  esp_adc_cal_characterize(ADC_UNIT_1, ADC_ATTEN_DB_12, ADC_WIDTH_BIT_12, 1100, &s_adc);
  s_adcReady = true;
}

static inline int rawNow() { return adc1_get_raw(ADC1_CHANNEL_7); }

// Same scale as power::batteryMv(): divider /2, then the multimeter correction.
static uint16_t rawToMv(int raw) {
  if (raw <= 0) return 0;
  const uint32_t pin = esp_adc_cal_raw_to_voltage(static_cast<uint32_t>(raw), &s_adc);
  const int32_t mv = static_cast<int32_t>(pin * 2) * (1000 + BAT_ADC_CAL_PERMIL) / 1000;
  return static_cast<uint16_t>(mv < 0 ? 0 : (mv > 0xFFFF ? 0xFFFF : mv));
}

// Fast window from t0 (esp_timer us): lowest reading, when, and how many samples. Each new low goes to
// RTC memory at once: a brown-out inside the window leaves what was seen until then.
static void window(int64_t t0, uint16_t& vMin, uint16_t& minUs, uint16_t& samples) {
  int minRaw = 4096;
  uint32_t n = 0;
  for (;;) {
    const int64_t dt = esp_timer_get_time() - t0;
    if (dt >= DIAG_RAIL_WINDOW_US) break;
    const int raw = rawNow();
    ++n;
    if (raw > 0 && raw < minRaw) {
      minRaw = raw;
      vMin = rawToMv(raw);
      minUs = static_cast<uint16_t>(dt > 65535 ? 65535 : dt);
    }
  }
  samples = static_cast<uint16_t>(n > 65535 ? 65535 : n);
}

// Slow sampling through the session (every 2 ms): lowest reading per phase, in RTC memory.
static volatile uint16_t* phaseField(TrialRec& t, uint8_t s) {
  switch (s) {
    case kRailSettle: return &t.vSettle;
    case kPwrkey:
    case kBoot: return &t.vBoot;
    case kSim:
    case kSetup:
    case kRegister: return &t.vReg;
    case kPdp: return &t.vPdp;
    case kHttps:
    case kOta: return &t.vHttps;
    case kGpsSearch: return &t.vGps;
    default: return nullptr;
  }
}

static void monitorTask(void*) {
  while (s_monRun) {
    Ring& r = ring();
    if (r.open) {
      volatile uint16_t* f = phaseField(r.rec[r.cur], s_step);
      if (f != nullptr) {
        const uint16_t mv = rawToMv(rawNow());
        if (mv != 0 && (*f == 0 || mv < *f)) *f = mv;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  s_monTask = nullptr;
  vTaskDelete(nullptr);
}

static void monitorStart() {
  if (s_monTask != nullptr) return;
  s_monRun = true;
  if (xTaskCreatePinnedToCore(monitorTask, "diag-vbat", 3072, nullptr, 1, &s_monTask, 0) != pdPASS) {
    s_monRun = false;
    s_monTask = nullptr;
  }
}

static void monitorStop() {
  s_monRun = false;
  for (int i = 0; i < 40 && s_monTask != nullptr; ++i) delay(5);
}

// ------------------------------------------------------------------ brown-out threshold
// RTC_CNTL_DBROWN_OUT_THRES: 0 = 2.43 V (this build's level, Arduino's sdkconfig) ... 7 = 2.80 V
// (ESP-IDF Kconfig help, approximate). Raised only around the switch-on: a dip below it then resets the
// ESP32 exactly as a real brown-out does (ESP-IDF's handler, then the hardware reset), cleanly.
static uint8_t bodGet() { return static_cast<uint8_t>(REG_GET_FIELD(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_DBROWN_OUT_THRES)); }
static void bodSet(uint8_t level) { REG_SET_FIELD(RTC_CNTL_BROWN_OUT_REG, RTC_CNTL_DBROWN_OUT_THRES, level & 7u); }

static inline void barrier() { __asm__ __volatile__("memw" ::: "memory"); }

// ------------------------------------------------------------------ soft starts
// Both start from IO12 low, as a plain output with its hold released, and end with it low; the caller's
// on() then raises it for good (power::outRelease(): pinMode() reconnects the pad to the GPIO output, and
// digitalWrite() the edge). They return at once, and the caller raises IO12 straight away: Q8's gate
// relaxes in about 130 us and the GPS rail (Q11) empties in a few milliseconds, so anything slow (the
// RMT's release, the log) waits for softDone(), after the edge. Meanwhile the 18650 is sampled and the
// breadcrumb kept in RTC memory: after a brown-out the record says how far the pulses had gone.

static void rampSample(TrialRec& t, int& minRaw, uint16_t prog) {
  t.rampProg = prog;
  const int raw = rawNow();
  if (raw > 0 && raw < minRaw) {
    minRaw = raw;
    t.vRampMin = rawToMv(raw);
    t.rampMinProg = prog;
  }
  barrier();
}

// Variant kRamp: one RMT tick (12.5 ns) high per pulse, the period shrinking from DIAG_RAMP_T0_US to
// DIAG_RAMP_T1_US over DIAG_RAMP_MS (diagcore::Ramp). The ~2200 pulses are written at once from a heap
// buffer: the driver's interrupt refills the channel's eight memory blocks half by half (every 256
// pulses, 1.3 ms at the shortest period), so the train has no gap. Its end is seen by polling, within
// one 18650 sample (tens of microseconds).
static rmt_item32_t* s_rampItems = nullptr;
static bool s_rampRmt = false;
static uint32_t s_rampPulses = 0;

static void rampIo12(TrialRec& t) {
  power::outRelease(MODEM_POWERON_PIN, LOW);
  size_t n = 0;
  float period = 0.0f;
  Ramp g = rampInit(DIAG_RAMP_T0_US, DIAG_RAMP_T1_US, DIAG_RAMP_MS * 1000.0f);
  while (rampNext(g, period)) ++n;
  s_rampPulses = n;
  if (n > 0) {
    s_rampItems = static_cast<rmt_item32_t*>(
        heap_caps_malloc(n * sizeof(rmt_item32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  }
  rmt_config_t cfg = RMT_DEFAULT_CONFIG_TX(static_cast<gpio_num_t>(MODEM_POWERON_PIN), RMT_CHANNEL_0);
  cfg.clk_div = 1;                           // APB 80 MHz: 12.5 ns ticks
  cfg.mem_block_num = 8;                     // no other RMT user in this firmware
  cfg.tx_config.carrier_en = false;
  cfg.tx_config.loop_en = false;
  cfg.tx_config.idle_output_en = true;
  cfg.tx_config.idle_level = RMT_IDLE_LEVEL_LOW;
  if (s_rampItems != nullptr && rmt_config(&cfg) == ESP_OK) {
    s_rampRmt = rmt_driver_install(cfg.channel, 0, 0) == ESP_OK;
  }
  if (!s_rampRmt) {
    t.rampEnd = kRampNoRmt;
    barrier();
    power::outRelease(MODEM_POWERON_PIN, LOW);   // the pad back to the GPIO output, if rmt_config took it
    return;
  }
  g = rampInit(DIAG_RAMP_T0_US, DIAG_RAMP_T1_US, DIAG_RAMP_MS * 1000.0f);
  for (size_t i = 0; i < n && rampNext(g, period); ++i) {
    s_rampItems[i].val = 0;
    s_rampItems[i].duration0 = 1;
    s_rampItems[i].level0 = 1;
    s_rampItems[i].duration1 = rampLowTicks(period);
    s_rampItems[i].level1 = 0;
  }
  int minRaw = 4096;
  bool stuck = false;
  const int64_t start = esp_timer_get_time();
  const int64_t limit = start + (DIAG_RAMP_MS + 300) * 1000LL;
  if (rmt_write_items(cfg.channel, s_rampItems, static_cast<int>(n), false) != ESP_OK) {
    stuck = true;
  } else {
    while (rmt_wait_tx_done(cfg.channel, 0) != ESP_OK) {
      const int64_t now = esp_timer_get_time();
      if (now > limit) {
        stuck = true;
        break;
      }
      rampSample(t, minRaw, rampProgDs(now - start));
    }
  }
  const uint16_t took = rampProgDs(esp_timer_get_time() - start);
  if (stuck) {
    rmt_tx_stop(cfg.channel);
    power::outRelease(MODEM_POWERON_PIN, LOW);
  }
  t.rampEnd = stuck ? kRampTimeout : (took == 0 ? 1 : took);
  barrier();
}

// Variant kPulses: LilyGO issue #61's sequence (lib/telemetry_core/rail.h, the production firmware's soft start),
// IO12 up for 2, 5, 10, 20 and 20 us, rail::kGapMs apart (interrupts masked for the pulse only, so that none
// stretches it), the 18650 sampled in the gaps.
static void pulsesIo12(TrialRec& t) {
  power::outRelease(MODEM_POWERON_PIN, LOW);
  int minRaw = 4096;
  for (uint8_t i = 0; i < rail::kPulses; ++i) {
    const uint16_t prog = static_cast<uint16_t>(i + 1);
    t.rampProg = prog;
    barrier();
    portDISABLE_INTERRUPTS();
    GPIO.out_w1ts = BIT(MODEM_POWERON_PIN);
    esp_rom_delay_us(rail::kPulseUs[i]);
    GPIO.out_w1tc = BIT(MODEM_POWERON_PIN);
    portENABLE_INTERRUPTS();
    const int64_t t0 = esp_timer_get_time();
    while (esp_timer_get_time() - t0 < static_cast<int64_t>(rail::kGapMs) * 1000LL) rampSample(t, minRaw, prog);
  }
  t.rampEnd = static_cast<uint16_t>(rail::kPulses + 1);
  barrier();
}

// After the edge and its window: the RMT and its buffer released, then the log.
static void softDone(const TrialRec& t) {
  if (t.variant == kRamp) {
    if (s_rampRmt) rmt_driver_uninstall(RMT_CHANNEL_0);
    s_rampRmt = false;
    heap_caps_free(s_rampItems);
    s_rampItems = nullptr;
    if (t.rampEnd == kRampNoRmt) {
      LOGF("diag: RMT unavailable, plain switch-on");
      return;
    }
    LOGF("diag: ramp %s, %u pulses in %u.%u ms, 18650 lowest %u mV at %u.%u ms",
         t.rampEnd == kRampTimeout ? "STOPPED" : "done", static_cast<unsigned>(s_rampPulses),
         static_cast<unsigned>(t.rampEnd / 10), static_cast<unsigned>(t.rampEnd % 10),
         static_cast<unsigned>(t.vRampMin), static_cast<unsigned>(t.rampMinProg / 10),
         static_cast<unsigned>(t.rampMinProg % 10));
  } else if (t.variant == kPulses) {
    LOGF("diag: %u pulses done, 18650 lowest %u mV after pulse %u", static_cast<unsigned>(rail::kPulses),
         static_cast<unsigned>(t.vRampMin), static_cast<unsigned>(t.rampMinProg));
  }
}

// ------------------------------------------------------------------ trials

void boot(int resetReason) {
  Ring& r = ring();
  if (!valid(r)) {
    ringInit(r, kRingMagic);
    LOGF("diag: trial memory initialised (%u bytes at 0x%08x)", static_cast<unsigned>(sizeof(Ring)),
         static_cast<unsigned>(kRingAddr));
    return;
  }
  if (r.railOn) {                            // a reset cut the rail (earlyBoot usually saw it first)
    r.railOn = 0;
    r.railOffAt = time(nullptr);
  }
  if (!r.open) return;
  const TrialRec& t = r.rec[r.cur];
  closeOnReset(r, resetReason);
  LOGF("diag: trial #%u cut by reset %d during step %u at level %u (outcome %u)%s, modem cuts %u",
       static_cast<unsigned>(t.seq), resetReason, static_cast<unsigned>(t.step),
       static_cast<unsigned>(t.bodLevel), static_cast<unsigned>(t.outcome),
       r.retryDue ? ", retry now" : (r.sleepFirst ? ", sleep first" : ""), static_cast<unsigned>(r.modemCuts));
}

static bool trialsActive(const Ring& r, uint16_t vbatMv) {
  return valid(r) && r.trialsDone < DIAG_TRIALS_MAX && r.modemCuts < DIAG_MODEM_CUTS_MAX && vbatMv != 0 &&
         vbatMv >= DIAG_MIN_MV;
}

bool trialNow(bool batteryOnly, uint16_t vbatMv) {
  s_trial = false;
  Ring& r = ring();
  if (!batteryOnly || !trialsActive(r, vbatMv)) return false;
  if (ota::pendingVerify()) {                // this session confirms the version: the production one
    LOGF("diag: no trial before this version is confirmed");
    return false;
  }
  if (r.sleepFirst) {
    LOGF("diag: no trial before the schedule's sleep (expected trip, or the retry failed too)");
    return false;
  }
  uint8_t variant = kRetry;
  uint8_t level = 0;
  if (r.retryDue) {
    r.retryDue = 0;
  } else {                                   // the first one too, after slot 0's sleep
    const Slot& s = slotAt(r.schedIdx);
    variant = s.variant;
    level = s.bodLevel;
    r.schedIdx++;
  }
  TrialRec& t = ringOpen(r);
  t.variant = variant;
  t.bodLevel = level;
  const int64_t now = time(nullptr);
  t.at = static_cast<uint32_t>(now);
  if (r.railOffAt > 0 && now >= r.railOffAt) {
    const int64_t off = now - r.railOffAt;
    t.offS = off > 0x7FFFFFFF ? 0x7FFFFFFFu : static_cast<uint32_t>(off);
  }
  t.vIdle = vbatMv;
  r.trialsDone++;
  barrier();
  s_trial = true;
  s_edgeDone = false;
  LOGF("diag: trial #%u (%u of %u), variant %u, threshold level %u, rail off for %ld s, 18650 %u mV",
       static_cast<unsigned>(t.seq), static_cast<unsigned>(r.trialsDone), static_cast<unsigned>(DIAG_TRIALS_MAX),
       static_cast<unsigned>(variant), static_cast<unsigned>(level),
       t.offS == 0xFFFFFFFFu ? -1L : static_cast<long>(t.offS), static_cast<unsigned>(vbatMv));
  return true;
}

bool inTrial() { return s_trial; }

void step(Step s) {
  s_step = s;
  Ring& r = ring();
  if (!s_trial || !r.open) return;
  TrialRec& t = r.rec[r.cur];
  t.step = s;
  if (s < kPowerOff && s > t.reached) t.reached = s;
  barrier();
}

// The instrumented switch-on of a trial: variant, threshold, fast sampling. `on` raises IO12 with the plain
// edge (soft = false: the variant decides what comes before it): power::modemRailOn() in the 4G session,
// power::gpsRailOn() for the GPS window of the away variants.
static void switchOn(void (*on)(), const char* what) {
  Ring& r = ring();
  TrialRec& t = r.rec[r.cur];
  switchon::railUp();                        // the trial's own soft start comes first: its step, its rest (rail off)
  adcInit();
  const uint8_t variant = t.variant;
  const uint8_t level = t.bodLevel;
  const uint8_t levelBuild = bodGet();
  const uint32_t mhz = getCpuFrequencyMhz();
  if (variant == kSlow) setCpuFrequencyMhz(80);
  if (variant == kBuck) {
    // No help on the wiring of docs/hardware.md: the buck's output goes to P1 "POWR" (SOLAR_IN), which feeds
    // only the CN3065 charger; VBUS, D20 and the board's supply never see it (schematic V1.4, page 4). For a box
    // whose buck feeds VBUS instead.
    power::setCharge(true);
    delay(DIAG_BUCK_ASSIST_MS);
  }
  step(kRailOn);
  if (level != levelBuild) bodSet(level);
  barrier();
  if (variant == kRamp) {
    rampIo12(t);                             // the soft start; back at its last pulse, IO12 low
  } else if (variant == kPulses) {
    pulsesIo12(t);
  }
  const int64_t t0 = esp_timer_get_time();
  on();                                      // the edge, straight after the soft start
  window(t0, t.vRailMin, t.railMinUs, t.railSamples);
  if (variant == kBuck) {
    uint16_t us = 0, n = 0;
    const int64_t t1 = esp_timer_get_time();
    power::setCharge(false);                 // a VBUS supply falls: Q5/Q6 hand the board back to the cell
    window(t1, t.vSwitchMin, us, n);
  }
  if (level != levelBuild) bodSet(levelBuild);
  barrier();
  // Breadcrumb at once: from here on the threshold is the production one, so a brown-out is a real
  // failure, never an expected trip (those need the step RAILON).
  step(kRailSettle);
  if (variant == kSlow) setCpuFrequencyMhz(mhz);
  softDone(t);
  LOGF("diag: rail on (%s), 18650 lowest %u mV at %u us (%u samples)%s", what, static_cast<unsigned>(t.vRailMin),
       static_cast<unsigned>(t.railMinUs), static_cast<unsigned>(t.railSamples),
       variant == kBuck ? ", buck then off" : "");
  monitorStart();
}

void railOn() {
  Ring& r = ring();
  if (!s_trial || !r.open || s_edgeDone) {
    // Not a trial (car supplying us): as the production firmware, soft start included. Away variants: IO12
    // has been up since the GPS window, whose switch-on was the measured one; this only tells power the
    // modem's turn came (a rail already up gets no pulse).
    power::modemRailOn();
    return;
  }
  switchOn([] { power::modemRailOn(false); }, "modem");
}

void gpsRailOn() {
  Ring& r = ring();
  if (!s_trial || !r.open || !awayCycle(r.rec[r.cur].variant) || s_edgeDone) {
    power::gpsRailOn();                      // not this trial's switch-on: as the production firmware
    return;
  }
  switchOn([] { power::gpsRailOn(false); }, "GPS window");
  s_edgeDone = true;
}

bool forceGps() {
  Ring& r = ring();
  return s_trial && r.open && awayCycle(r.rec[r.cur].variant);
}

void noteGps(bool fix, uint32_t waitedMs) {
  Ring& r = ring();
  if (!s_trial || !r.open) return;
  uint32_t ds = waitedMs / 100;
  if (ds == 0) ds = 1;                       // the sign carries the fix: never 0 once searched
  if (ds > 32767) ds = 32767;
  r.rec[r.cur].gpsDs = static_cast<int16_t>(fix ? static_cast<int32_t>(ds) : -static_cast<int32_t>(ds));
  barrier();
}

// timeKnown false: the deadline handler, which may not read the clock (power.cpp, modemSafe()); the off time unknown.
void railState(bool on, bool timeKnown) {
  Ring& r = ring();
  if (!valid(r)) return;
  if (on) {
    r.railOn = 1;
  } else if (r.railOn) {
    r.railOn = 0;
    r.railOffAt = timeKnown ? time(nullptr) : 0;
  }
}

// For a buck that feeds VBUS: it kept the rail on through the sleep (D20 -> Q7), whatever IO12 says. Cut at the
// start of the wake, it ends the rail's on time. On SOLAR_IN it does nothing to the rail: the off time then comes
// out too short, for the first trial after a charge only.
void vbusGone() {
  Ring& r = ring();
  if (valid(r) && !r.railOn) r.railOffAt = time(nullptr);
}

void noteCbc(uint16_t mv) {
  Ring& r = ring();
  if (s_trial && r.open) r.rec[r.cur].cbcMv = mv;
}

void noteSession(int csq, uint32_t ms) {
  Ring& r = ring();
  if (!s_trial || !r.open) return;
  TrialRec& t = r.rec[r.cur];
  t.csq = static_cast<int8_t>(csq < -128 ? -128 : (csq > 127 ? 127 : csq));
  const uint32_t ds = ms / 100;
  t.upDs = static_cast<uint16_t>(ds > 65535 ? 65535 : ds);
}

void noteHttp(int code) {
  Ring& r = ring();
  if (s_trial && r.open) r.rec[r.cur].http = static_cast<int16_t>(code);
}

void endTrial(bool published) {
  monitorStop();
  Ring& r = ring();
  if (!s_trial || !r.open) return;
  TrialRec& t = r.rec[r.cur];
  t.outcome = published ? kOk : kFailed;
  r.open = 0;
  s_trial = false;
  barrier();
  LOGF("diag: trial #%u %s (reached step %u), lows: rail %u, settle %u, boot %u, reg %u, pdp %u, https %u mV, "
       "modem %u mV",
       static_cast<unsigned>(t.seq), published ? "sent" : "FAILED", static_cast<unsigned>(t.reached),
       static_cast<unsigned>(t.vRailMin), static_cast<unsigned>(t.vSettle), static_cast<unsigned>(t.vBoot),
       static_cast<unsigned>(t.vReg), static_cast<unsigned>(t.vPdp), static_cast<unsigned>(t.vHttps),
       static_cast<unsigned>(t.cbcMv));
}

uint32_t sleepS(bool batteryOnly, uint16_t vbatMv, uint32_t productionS) {
  Ring& r = ring();
  // No trial possible (car supplying us, 18650 under DIAG_MIN_MV, trials over): the production pace, so
  // that a low battery never wakes more often than the production firmware does.
  if (!batteryOnly || !trialsActive(r, vbatMv)) return productionS;
  r.sleepFirst = 0;
  return slotAt(r.schedIdx).offS;            // the off time of the next slot (a retry takes no slot)
}

void appendJson(char* json, size_t cap) {
  Ring& r = ring();
  if (!valid(r) || r.count == 0 || json == nullptr) return;
  static char frag[kHeaderMaxChars + kReportRecs * kRecMaxChars + 1];
  const size_t len = strlen(json);
  if (len < 2 || json[len - 1] != '}' || len + 2 >= cap) return;
  // Room left: the closing brace becomes a comma, then the fragment, the brace and the terminator.
  const size_t room = cap - len - 1;
  const size_t fragCap = room < sizeof(frag) ? room : sizeof(frag);
  const uint8_t left = r.trialsDone >= DIAG_TRIALS_MAX ? 0 : static_cast<uint8_t>(DIAG_TRIALS_MAX - r.trialsDone);
  const size_t n = encodeFit(r, left, frag, fragCap, kReportRecs);
  if (n == 0 || len + n + 2 > cap) {
    LOGF("diag: no room for the records in this report (%u bytes)", static_cast<unsigned>(len));
    return;
  }
  json[len - 1] = ',';
  memcpy(json + len, frag, n);
  json[len + n] = '}';
  json[len + n + 1] = '\0';
}

}  // namespace diag

#endif  // DIAG_LTE
