// Board power: pin states that must survive deep sleep, battery reading, charge control,
// the CAN transceiver supply, the modem rail, and the wake-cycle deadline.
#pragma once
#include <stdint.h>

namespace power {

// First thing at every boot: modem off, GPS in Standby, CAN transceiver off.
// On a boot that is not a timer wake the buck is also forced off; after a timer wake its held state
// is kept until the CAN probe decides.
void earlyBoot(bool coldBoot);

// If the wake cycle is still running after `seconds`, shut the modem down, cut every radio and
// deep-sleep anyway. secondsLeft() is what remains before that.
void     armDeadline(uint32_t seconds);
uint32_t secondsLeft();
void     extendDeadline(uint32_t seconds);   // re-arm it `seconds` from now (car test wait, LTE download)

uint16_t batteryMv();             // 0 = ADC failure

void canTransceiver(bool on);
void setCharge(bool on);          // our buck's EN, held through deep sleep
void gpsRun(bool run);            // L76K WAKEUP

// Drive a pin that may be held, then release its hold.
void outRelease(int pin, int level);

// IO12 up: the modem rail, which also supplies the GPS (Q7 -> Q8, Q11). A rail that is off starts with LilyGO
// issue #61's pulses (lib/telemetry_core/rail.h, ~0.3 s), then the edge; one already up stays as it is (no pulse:
// it would cut the supply under a running GPS). soft = false: the plain edge, for the diagnostic build's own
// switch-ons (src/diag_lte.cpp).
void modemRailOn(bool soft = true);   // the deadline then knows the modem may be running
void gpsRailOn(bool soft = true);     // for the GPS only, modem off (see power.cpp)
void modemSafe();                 // rail off, PWRKEY and RESET released; all three held
void railTopUp();                 // rail off: its capacitors topped up, by the pulses of a switch-on alone

// Deep sleep; also clears the crash streak (this wake cycle went to its end).
[[noreturn]] void deepSleep(uint32_t seconds);
// Firmware on trial (OTA): every sleep, the deadline's included, becomes a restart. The Arduino core's
// bootloader fast-boots the same image on a deep-sleep wake (BOOTLOADER_SKIP_VALIDATE_IN_DEEP_SLEEP)
// and would keep an unconfirmed version; a restart goes through the full boot, which returns to the
// previous one.
void restartInsteadOfSleep(bool on);

}  // namespace power
