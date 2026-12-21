// Wiring check on the bench, once the CAN transceiver and the buck are soldered: the two pins we added
// are switched by hand from the serial console while a multimeter checks the result.
//   t / T   transceiver on / off (GPIO14 = its supply, strongest drive): >= 3.0 V on its "3.3V" pin
//   c / C   buck on / off (GPIO13 = EN): 5.0 V on VOUT with 12 V on VIN, 0 V when off
//   s       status line now
// A status line every 2 s: 18650 voltage, both pins, and GPIO34 (the transceiver's R output: HIGH when
// powered with no bus, which reads recessive). The reset reason is printed at every start: a brown-out
// when the PH2.0 plug is connected would show here. Both pins go back off after 10 min on their own.
// Without USB: if no key arrives within 15 s of a start, the buck is switched on by itself for 5 min, so
// that charging through the PH2.0 plug can be checked on the 18650 alone (unplugging the USB resets the
// board). Any key cancels it.
// Modem rail, PWRKEY, RESET, GPS and the optional diagnostic transceiver are held in their safe states.
//   pio run -e wiring-check -t upload   then   pio device monitor
#include <Arduino.h>
#include <driver/gpio.h>
#include <esp_system.h>

#include "board.h"

static const uint32_t kAutoOffMs = 10UL * 60UL * 1000UL;
static const uint32_t kStatusMs = 2000;
static const uint32_t kAutoStartMs = 15000;
static const uint32_t kAutoChargeMs = 5UL * 60UL * 1000UL;

static bool     s_xcvr = false;
static bool     s_charge = false;
static uint32_t s_xcvrSinceMs = 0;
static uint32_t s_chargeSinceMs = 0;
static uint32_t s_lastStatusMs = 0;
static bool     s_autoPending = true;            // cancelled by any key
static bool     s_autoCharge = false;

static void out(int pin, int level) {
  gpio_hold_dis(static_cast<gpio_num_t>(pin));   // a hold left by the main firmware would freeze the pad
  pinMode(pin, OUTPUT);
  digitalWrite(pin, level);
}

static uint32_t batteryMv() {
  uint32_t acc = 0;
  for (int i = 0; i < 8; ++i) acc += analogReadMilliVolts(BAT_ADC_PIN);
  return acc / 8 * 2;
}

static const char* resetText(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON:  return "power-on";
    case ESP_RST_EXT:      return "external pin";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:  return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT:      return "other watchdog";
    case ESP_RST_DEEPSLEEP:return "deep sleep";
    case ESP_RST_BROWNOUT: return "BROWN-OUT";
    case ESP_RST_SDIO:     return "SDIO";
    default:               return "unknown";
  }
}

static void setXcvr(bool on) {
  out(CAN_XCVR_PWR_PIN, on ? CAN_XCVR_PWR_ON : !CAN_XCVR_PWR_ON);
  if (on) gpio_set_drive_capability(static_cast<gpio_num_t>(CAN_XCVR_PWR_PIN), GPIO_DRIVE_CAP_3);
  s_xcvr = on;
  s_xcvrSinceMs = millis();
  Serial.printf(">> transceiver %s (GPIO14 %s)\n", on ? "ON" : "off", on ? "HIGH" : "LOW");
}

static void setCharge(bool on) {
  out(CHARGE_EN_PIN, on ? HIGH : LOW);
  s_charge = on;
  s_chargeSinceMs = millis();
  Serial.printf(">> buck %s (GPIO13 %s)\n", on ? "ON" : "off", on ? "HIGH" : "LOW");
}

static void status() {
  Serial.printf("[%5lus] battery %4lu mV | transceiver %-3s | buck %-3s | GPIO34 (R) %d\n",
                static_cast<unsigned long>(millis() / 1000), static_cast<unsigned long>(batteryMv()),
                s_xcvr ? "ON" : "off", s_charge ? "ON" : "off", digitalRead(CAN_RX_PIN));
}

void setup() {
  // Safe states first, as the main firmware's earlyBoot() does.
  out(DIAG_XCVR_PWR_PIN, !DIAG_XCVR_PWR_ON);
  out(MODEM_POWERON_PIN, LOW);
  out(MODEM_PWRKEY_PIN, LOW);
  out(MODEM_RESET_PIN, !MODEM_RESET_LEVEL);
  out(GPS_WAKEUP_PIN, LOW);
  pinMode(CAN_TX_PIN, INPUT);
  pinMode(CAN_RX_PIN, INPUT);                    // input-only pad, no internal pull
  setXcvr(false);
  setCharge(false);

  Serial.begin(115200);
  delay(300);
  Serial.printf("\n=== wiring check === reset reason: %s\n", resetText(esp_reset_reason()));
  Serial.println("keys: t/T transceiver on/off, c/C buck on/off, s status");
  status();
}

void loop() {
  while (Serial.available()) {
    const int key = Serial.read();
    if (s_autoPending) { s_autoPending = false; Serial.println("auto charge test cancelled"); }
    s_autoCharge = false;
    switch (key) {
      case 't': setXcvr(true); break;
      case 'T': setXcvr(false); break;
      case 'c': setCharge(true); break;
      case 'C': setCharge(false); break;
      case 's': status(); break;
      default: break;
    }
  }
  const uint32_t now = millis();
  if (s_autoPending && now >= kAutoStartMs) {
    s_autoPending = false;
    s_autoCharge = true;
    Serial.println("auto charge test: buck on for 5 min");
    setCharge(true);
  }
  if (s_autoCharge && now - s_chargeSinceMs >= kAutoChargeMs) {
    s_autoCharge = false;
    Serial.println("auto charge test over");
    setCharge(false);
  }
  if (s_xcvr && now - s_xcvrSinceMs >= kAutoOffMs) { Serial.println("auto-off after 10 min"); setXcvr(false); }
  if (s_charge && now - s_chargeSinceMs >= kAutoOffMs) { Serial.println("auto-off after 10 min"); setCharge(false); }
  if (now - s_lastStatusMs >= kStatusMs) {
    s_lastStatusMs = now;
    status();
  }
  delay(10);
}
