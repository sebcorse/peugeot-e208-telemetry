// Pin map and hardware constants: LilyGO T-A7670G, ESP32 version, PCB V1.4 (product Q425), with the additions of
// docs/hardware.md.
// Sources: LilyGO utilities.h (block LILYGO_T_A7670), examples/DeepSleep and
// examples/ExternalGPS_A7670G_Only, schematic T-A7670X-V1.4, SIMCom A7670 hardware manual V1.06,
// Quectel L76K Hardware Design V1.0, TI SN65HVD230 datasheet (SLOS346O).
#pragma once
#include <Arduino.h>

// ------------------------------------------------------------------ Modem (SIMCom A7670G)
#define SerialAT               Serial1
#define MODEM_UART_BAUD        115200
#define MODEM_TX_PIN           26    // ESP TX -> modem RX
#define MODEM_RX_PIN           27    // ESP RX <- modem TX
#define MODEM_DTR_PIN          25    // LOW = modem kept awake
#define MODEM_PWRKEY_PIN       4     // drives PWRKEY through a transistor: HIGH pulse = key pressed
#define MODEM_POWERON_PIN      12    // modem supply enable (also OR-ed with VBUS on the board).
                                     // Strapping pin (flash voltage): only ever HELD LOW, never high.
#define MODEM_RESET_PIN        5     // active HIGH; strapping pin. Held LOW (never pulsed by default).
#define MODEM_RESET_LEVEL      HIGH
#define MODEM_PWRKEY_ON_MS     100   // power-on pulse (manual: 50 ms typ.; LilyGO uses 100)
#define MODEM_PWRKEY_OFF_MS    3000  // power-off pulse (manual: >= 2.5 s), fallback after AT+CPOF
#define MODEM_RAIL_SETTLE_MS   2000  // after POWERON, as in LilyGO's DeepSleep example
#define MODEM_BOOT_WAIT_MS     15000 // manual: UART ready 11.1 s typ. after PWRKEY; press again after
#define MODEM_OFF_SETTLE_MS    3000  // manual: shutdown 2 s typ.; cut VBAT only after it (flash safety)
#define MODEM_CPOF_MAX_MS      9000  // manual: AT+CPOF takes up to 9 s (user data stored, network left), then the shutdown
#define MODEM_OFF_WAIT_MS      30000 // still answering this long after an order it accepted, or the key: cut anyway
#define MODEM_BOOT_MAX_MS      25000 // after the key, a modem that restarted by itself may take this long to answer
#define MODEM_OFF_MAX_S        150   // netcell::down() at worst: the cycle's deadline is pushed back for it

// ------------------------------------------------------------------ GPS (Quectel L76K, "G" variant)
#define SerialGPS              Serial2
#define GPS_UART_BAUD          9600
#define GPS_RX_PIN             22    // ESP RX <- L76K TX (NMEA)
#define GPS_TX_PIN             21    // ESP TX -> L76K RX
#define GPS_WAKEUP_PIN         19    // L76K WAKEUP, internal pull-up. LOW = Standby (20 uA, RF off),
                                     // released/HIGH = continuous mode (29 mA). Held LOW in deep sleep.

// ------------------------------------------------------------------ Board ADC
#define BAT_ADC_PIN            35    // 18650 voltage, behind a /2 divider

// ------------------------------------------------------------------ Our additions
// All free on V1.4 with no microSD card: the TF-card pull-ups R1-R3 are not populated (NC).
#define CAN_TX_PIN             32    // NOT WIRED. The TWAI driver needs a TX pin, but the
                                     // transceiver's D input is tied to its own VCC: in listen-only
                                     // mode the ESP32 still sends active error flags (errata; IDF's
                                     // workaround is off in the precompiled Arduino core), so the
                                     // only real guarantee of never transmitting is physical.
#define CAN_RX_PIN             34    // <- SN65HVD230 R (input-only pin: fine for RX)
#define CAN_XCVR_PWR_PIN       14    // powers the SN65HVD230 module directly (no MOSFET): receive-only, it
                                     // draws 10 mA typ, 17 max (TI); at maximum drive strength an ESP32 pin
                                     // guarantees VOH >= 2.64 V at 40 mA, so about 3.0 V or more at 17 mA,
                                     // within the transceiver's 3.0-3.6 V. Unpowered in deep sleep.
#define CAN_XCVR_PWR_ON        HIGH
#define CHARGE_EN_PIN          13    // -> EN of the 12 V -> 5 V buck; 10 k pull-down to GND = buck OFF by default

// ------------------------------------------------------------------ Optional diagnostic interface
// Reserved for a second SN65HVD230 on the PSA diagnostic CAN (OBD pins 3/8, behind the BSI gateway;
// pins 6/14 stay receive-only). This firmware NEVER powers it: its supply pin is held at the OFF level
// from the first instructions of every boot and through deep sleep. Free on V1.4 (no microSD card).
#define DIAG_XCVR_PWR_PIN      15    // P-MOSFET gate, 100 k pull-up: HIGH = unpowered (GPIO15's boot level)
#define DIAG_XCVR_PWR_ON       LOW
#define DIAG_CAN_TX_PIN        2     // -> transceiver B D (diag option only; the TWAI is re-routed here)
#define DIAG_CAN_RX_PIN        39    // <- transceiver B R (input-only pin)
