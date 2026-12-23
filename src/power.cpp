#include "power.h"

#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_rom_sys.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <soc/gpio_struct.h>

#include "board.h"
#include "config.h"
#include "diag_lte.h"
#include "log.h"
#include "rail.h"
#include "state.h"
#include "switch_on.h"

extern TaskHandle_t loopTaskHandle;   // Arduino core (cores/esp32/main.cpp): runs setup()

namespace power {

static esp_timer_handle_t s_deadline = nullptr;
static int64_t            s_deadlineAtUs = 0;
static volatile bool      s_modemRail = false;
static bool               s_railUp = false;      // IO12 driven high since the last modemSafe() (VBUS aside)
static volatile bool      s_inDeadline = false;  // onDeadline() runs: no time() (switch_on.h, railOff())

// Set a level and keep it held, through deep sleep too (gpio_deep_sleep_hold_en() before sleeping).
// While a pad is held, register writes are latched but the pad does not move: the level is written
// first, then the hold is released and re-armed, so the pad never glitches.
static void outHold(int pin, int level) {
  pinMode(pin, OUTPUT);
  digitalWrite(pin, level);
  gpio_hold_dis(static_cast<gpio_num_t>(pin));
  gpio_hold_en(static_cast<gpio_num_t>(pin));
}

void outRelease(int pin, int level) {
  pinMode(pin, OUTPUT);
  digitalWrite(pin, level);
  gpio_hold_dis(static_cast<gpio_num_t>(pin));
}

// The soft start (lib/telemetry_core/rail.h): IO12 from low, a plain output with its hold released so that the
// pulses reach the pad; interrupts masked for each pulse only, so that none is stretched; busy waits in between.
// Returns low, kGapMs after the last pulse: the caller's edge follows at once (Q8's gate relaxes in ~130 us, the
// GPS supply empties in a few ms: nothing slow in between).
static void railPulses() {
  outRelease(MODEM_POWERON_PIN, LOW);
  for (uint8_t i = 0; i < rail::kPulses; ++i) {
    portDISABLE_INTERRUPTS();
    GPIO.out_w1ts = BIT(MODEM_POWERON_PIN);
    esp_rom_delay_us(rail::kPulseUs[i]);
    GPIO.out_w1tc = BIT(MODEM_POWERON_PIN);
    portENABLE_INTERRUPTS();
    delayMicroseconds(rail::kGapMs * 1000u);
  }
}

// IO12 up. Off: the pulses first (unless soft is false), then the edge. Already up (the GPS window before the
// 4G session, or the GPS kept running while the car is on): kept as it is, no pulse.
static void railUp(bool soft) {
  diag::railState(true);
  if (!s_railUp) switchon::railUp();             // first: a brown-out from here on is known at the next boot
  if (!s_railUp && soft) railPulses();
  if (!s_railUp) switchon::railEdge();
  outRelease(MODEM_POWERON_PIN, HIGH);
  s_railUp = true;
}

void modemRailOn(bool soft) {
  s_modemRail = true;
  railUp(soft);
}

// The L76K is supplied by the modem rail (IO12, Q7 -> Q11). Raised for the GPS alone, the modem staying
// off (no PWRKEY): s_modemRail stays false, so that a deadline does not press PWRKEY, which would start
// the modem. netcell::up() raises it again with modemRailOn() (already up: no pulse); modemSafe() cuts it.
void gpsRailOn(bool soft) { railUp(soft); }

// Between two switch-ons, the rail's capacitors kept charged (docs/firmware.md, "Switching the modem on"): the pulses of
// a switch-on, without its final step, at every wake. Off for two minutes, they still held enough for a switch-on
// without any pulse (docs/modem-soft-start.md, "What was measured"); topped up every minute, they should never be empty.
void railTopUp() {
  if (s_railUp) return;                          // up: charged
  switchon::step(switchon::kTopUp);              // a brown-out in the pulses is then known at the next boot
  railPulses();                                  // returns low, a plain output
  outHold(MODEM_POWERON_PIN, LOW);               // held, as modemSafe() leaves it
  switchon::step(switchon::kOff);
}

void modemSafe() {
  outHold(MODEM_POWERON_PIN, LOW);               // strapping pin: LOW is also its safe boot level
  // Not at boot (earlyBoot(), the rail already off): setup() reads first where a reset stopped the switch-on.
  if (s_railUp) switchon::railOff(!s_inDeadline);
  s_railUp = false;
  diag::railState(false, !s_inDeadline);         // diagnostic build: dates the rail's off time
  outHold(MODEM_PWRKEY_PIN, LOW);
  outHold(MODEM_RESET_PIN, !MODEM_RESET_LEVEL);
  s_modemRail = false;
}

void gpsRun(bool run) {
  if (run) {
    outRelease(GPS_WAKEUP_PIN, HIGH);            // Standby -> continuous mode
  } else {
    outHold(GPS_WAKEUP_PIN, LOW);                // Standby, 20 uA
  }
}

void canTransceiver(bool on) {
  if (on) {
    outRelease(CAN_XCVR_PWR_PIN, CAN_XCVR_PWR_ON);
    // The pin is the transceiver's supply: strongest drive, so that it stays above 3.0 V at 17 mA.
    gpio_set_drive_capability(static_cast<gpio_num_t>(CAN_XCVR_PWR_PIN), GPIO_DRIVE_CAP_3);
    delay(5);
  } else {
    pinMode(CAN_TX_PIN, INPUT);                  // not wired, kept inert anyway
    outHold(CAN_XCVR_PWR_PIN, !CAN_XCVR_PWR_ON);
  }
}

void setCharge(bool on) {
  // Held through deep sleep so charging goes on between wakes. The hold also survives a core or
  // watchdog reset, which is why earlyBoot() forces the buck off on every boot that is not a timer
  // wake; the 10 k pull-down keeps it off whenever nothing drives the pin.
  outHold(CHARGE_EN_PIN, on ? HIGH : LOW);
}

// Optional diagnostic transceiver (OBD 3/8): unpowered, always, in this firmware.
static void diagTransceiverOff() { outHold(DIAG_XCVR_PWR_PIN, !DIAG_XCVR_PWR_ON); }

void earlyBoot(bool coldBoot) {
  diagTransceiverOff();
  modemSafe();
#if MODEM_RAIL_AT_BOOT
  modemRailOn();                                 // V1.2 workaround: rail on while the ESP32 draws little (the reports'
#endif                                           // rst_step then shows this switch-on, not where a reset stopped)
  gpsRun(false);
  canTransceiver(false);
  if (coldBoot) setCharge(false);
}

uint16_t batteryMv() {
  uint32_t acc = 0;
  for (int i = 0; i < 8; ++i) acc += analogReadMilliVolts(BAT_ADC_PIN);
  // Board divider /2 (LilyGO ReadBattery example), then the multimeter correction (config.h).
  // An ADC failure (0) stays 0: unknown.
  const int32_t mv = static_cast<int32_t>((acc / 8) * 2) * (1000 + BAT_ADC_CAL_PERMIL) / 1000;
  return static_cast<uint16_t>(mv < 0 ? 0 : (mv > 0xFFFF ? 0xFFFF : mv));
}

static volatile bool s_restartInsteadOfSleep = false;

[[noreturn]] static void sleepNow(uint32_t seconds, bool flushLog) {
  diagTransceiverOff();
  gpsRun(false);                                 // WAKEUP low before its supply (the modem rail) goes
  modemSafe();
  canTransceiver(false);
  g_st.crashStreak = 0;                          // this cycle reached its end
  if (s_restartInsteadOfSleep) {
#if LOG_ENABLED
    if (flushLog) Serial.flush();
#endif
    esp_rom_printf("OTA: version on trial not confirmed, restarting: the bootloader returns to the previous one\n");
    esp_restart();
  }
  gpio_deep_sleep_hold_en();                     // keeps the holds of non-RTC pads (GPIO5, GPIO19)
  esp_sleep_enable_timer_wakeup(static_cast<uint64_t>(seconds) * 1000000ULL);
#if LOG_ENABLED
  if (flushLog) Serial.flush();
#else
  (void)flushLog;
#endif
  esp_deep_sleep_start();
}

// Runs in the esp_timer task, on the other core than setup(). Suspend setup() first so that it cannot
// re-arm a pin behind us, then use only GPIO calls and the ROM printf: setup() may have been stopped
// while holding the UART or Wi-Fi locks.
static void onDeadline(void*) {
  if (loopTaskHandle != nullptr) vTaskSuspend(loopTaskHandle);
  s_inDeadline = true;
  g_st.deadlineHits++;
  g_st.pending = true;
  esp_rom_printf("DEADLINE: wake cycle overran %u s, emergency sleep\n",
                 static_cast<unsigned>(CYCLE_DEADLINE_S));
  if (s_modemRail) {
    // Clean shutdown without the UART: long PWRKEY press, then the manual's shutdown time before the
    // rail is cut (cutting VBAT of a running A7670 can damage its flash).
    gpio_set_level(static_cast<gpio_num_t>(MODEM_PWRKEY_PIN), 1);
    vTaskDelay(pdMS_TO_TICKS(MODEM_PWRKEY_OFF_MS));
    gpio_set_level(static_cast<gpio_num_t>(MODEM_PWRKEY_PIN), 0);
    vTaskDelay(pdMS_TO_TICKS(MODEM_OFF_SETTLE_MS));
  }
  sleepNow(SLEEP_AFTER_DEADLINE_S, false);
}

void armDeadline(uint32_t seconds) {
  esp_timer_create_args_t args = {};
  args.callback = &onDeadline;
  args.name = "cycle-deadline";
  if (esp_timer_create(&args, &s_deadline) == ESP_OK) {
    s_deadlineAtUs = esp_timer_get_time() + static_cast<int64_t>(seconds) * 1000000LL;
    esp_timer_start_once(s_deadline, static_cast<uint64_t>(seconds) * 1000000ULL);
  }
}

void extendDeadline(uint32_t seconds) {
  if (s_deadline == nullptr) return;
  esp_timer_stop(s_deadline);
  s_deadlineAtUs = esp_timer_get_time() + static_cast<int64_t>(seconds) * 1000000LL;
  esp_timer_start_once(s_deadline, static_cast<uint64_t>(seconds) * 1000000ULL);
}

uint32_t secondsLeft() {
  if (s_deadline == nullptr) return CYCLE_DEADLINE_S;
  const int64_t left = (s_deadlineAtUs - esp_timer_get_time()) / 1000000LL;
  return left > 0 ? static_cast<uint32_t>(left) : 0;
}

void restartInsteadOfSleep(bool on) { s_restartInsteadOfSleep = on; }

void deepSleep(uint32_t seconds) {
  if (s_deadline != nullptr) esp_timer_stop(s_deadline);
  sleepNow(seconds, true);
}

}  // namespace power
