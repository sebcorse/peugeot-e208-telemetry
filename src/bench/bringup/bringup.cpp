// First power-up of the LilyGO T-A7670G on the bench: powered by USB, the 18650 in its holder if
// there is one, nothing else wired. One check after another, each result logged at 115200 baud:
//   1. board: chip, flash, reset reason (a brown-out means the supply cannot carry the modem)
//   2. 18650 voltage (ADC behind the board's /2 divider)
//   3. GPS (L76K): NMEA flow, satellites in view, time to first fix; it keeps running meanwhile
//   4. modem start: does it answer before any PWRKEY press (VBUS powers its rail), then PWRKEY alone
//      as the SIMCom manual wants, LilyGO's RESET-then-PWRKEY sequence only as a last resort
//   5. SIM, read only: a PIN is never sent (a wrong one counts towards the PUK lock)
//   6. LTE registration (LTE only, APN from secrets.h), signal, operator, band
//   7. data: IP address, one plain HTTP GET
//   8. a status line every 10 s for 10 min, then a clean modem shutdown (AT+CPOF, then the rail)
// Build and flash:  pio run -e bringup -t upload   then   pio device monitor
// The position is printed rounded to 0.01 degree (about 1 km): enough to see that it is plausible.
#include <Arduino.h>
#include <TinyGPS++.h>
#include <esp_system.h>
#include <stdlib.h>

#include "board.h"
#include "config.h"
#include "secrets_select.h"

static const uint32_t kWatchMs = 10UL * 60UL * 1000UL;

static TinyGPSPlus    s_gps;
static const char*    kGsv[] = {"GPGSV", "GLGSV", "GAGSV", "BDGSV", "GBGSV", "GQGSV"};
static TinyGPSCustom* s_inView[sizeof(kGsv) / sizeof(kGsv[0])];
static uint32_t       s_gpsStartMs = 0;
static uint32_t       s_ttffMs = 0;
static String         s_resp;

// ------------------------------------------------------------------ GPS
static void pump() {
  while (SerialGPS.available()) s_gps.encode(static_cast<char>(SerialGPS.read()));
  if (!s_ttffMs && s_gpsStartMs && s_gps.location.isValid()) s_ttffMs = millis() - s_gpsStartMs;
}

// delay() that keeps feeding the GPS parser (9600 baud fills a small UART buffer in a fraction of a second)
static void wait(uint32_t ms) {
  for (const uint32_t t0 = millis(); millis() - t0 < ms;) {
    pump();
    delay(5);
  }
}

static void gpsLine() {
  int inView = 0;
  for (TinyGPSCustom* c : s_inView)
    if (c->isValid() && c->age() < 5000) inView += atoi(c->value());
  if (s_gps.location.isValid() && s_gps.location.age() < 5000) {
    Serial.printf("GPS fix: %u satellites used, %d in view, HDOP %.1f, position %.2f %.2f, first fix %u s after start\n",
                  static_cast<unsigned>(s_gps.satellites.isValid() ? s_gps.satellites.value() : 0), inView,
                  s_gps.hdop.isValid() ? s_gps.hdop.hdop() : 99.0, s_gps.location.lat(), s_gps.location.lng(),
                  static_cast<unsigned>(s_ttffMs / 1000));
  } else {
    Serial.printf("GPS no fix yet: %d satellites in view, %u NMEA chars, %u good / %u bad sentences\n", inView,
                  static_cast<unsigned>(s_gps.charsProcessed()), static_cast<unsigned>(s_gps.passedChecksum()),
                  static_cast<unsigned>(s_gps.failedChecksum()));
  }
}

// ------------------------------------------------------------------ modem
// Sends a command and collects its lines until OK, ERROR, +CME/+CMS ERROR or the timeout. Returns true
// on OK; the other lines (echo and blanks dropped) stay in s_resp, joined with " | ".
static bool at(const String& cmd, uint32_t timeoutMs = 3000, bool show = true) {
  while (SerialAT.available()) SerialAT.read();
  SerialAT.print(cmd);
  SerialAT.print("\r\n");
  s_resp = "";
  String line;
  bool ok = false, done = false;
  for (const uint32_t t0 = millis(); !done && millis() - t0 < timeoutMs;) {
    pump();
    while (!done && SerialAT.available()) {
      const char c = static_cast<char>(SerialAT.read());
      if (c == '\r') continue;
      if (c != '\n') {
        line += c;
        continue;
      }
      line.trim();
      if (line == "OK") {
        ok = done = true;
      } else if (line.length() && line != cmd) {
        if (s_resp.length()) s_resp += " | ";
        s_resp += line;
        done = line == "ERROR" || line.startsWith("+CME ERROR") || line.startsWith("+CMS ERROR");
      }
      line = "";
    }
    delay(2);
  }
  if (show) Serial.printf("  > %-30s %s %s\n", cmd.c_str(), ok ? "OK " : (done ? "ERR" : "---"), s_resp.c_str());
  return ok;
}

// Waits for an unsolicited line starting with prefix (shows the other lines), returns it, "" if none.
static String waitUrc(const char* prefix, uint32_t timeoutMs) {
  String line;
  for (const uint32_t t0 = millis(); millis() - t0 < timeoutMs;) {
    pump();
    while (SerialAT.available()) {
      const char c = static_cast<char>(SerialAT.read());
      if (c == '\r') continue;
      if (c != '\n') {
        line += c;
        continue;
      }
      line.trim();
      if (line.startsWith(prefix)) return line;
      if (line.length()) Serial.printf("  < %s\n", line.c_str());
      line = "";
    }
    delay(5);
  }
  return "";
}

static bool answers(uint32_t ms) {
  for (const uint32_t t0 = millis(); millis() - t0 < ms;) {
    if (at("AT", 400, false)) return true;
    wait(100);
  }
  return false;
}

static void pwrkey(uint32_t ms) {
  digitalWrite(MODEM_PWRKEY_PIN, HIGH);   // through a transistor: HIGH = key pressed
  wait(ms);
  digitalWrite(MODEM_PWRKEY_PIN, LOW);
}

// Number after the first comma of "+CEREG: n,stat" (or of +CSQ), -1 if absent.
static int field(const char* prefix, int index) {
  const int p = s_resp.indexOf(prefix);
  if (p < 0) return -1;
  const char* s = s_resp.c_str() + p + strlen(prefix);
  for (int i = 0; i < index; ++i) {
    s = strchr(s, ',');
    if (!s) return -1;
    ++s;
  }
  return atoi(s);
}

static const char* regText(int stat) {
  switch (stat) {
    case 0: return "not registered, not searching";
    case 1: return "REGISTERED (home network)";
    case 2: return "searching";
    case 3: return "registration DENIED";
    case 5: return "REGISTERED (roaming)";
    case -1: return "no answer";
    default: return "other";
  }
}

static int regStat() {
  at("AT+CEREG?", 2000, false);
  return field("+CEREG:", 1);
}

static int csq() {
  at("AT+CSQ", 2000, false);
  return field("+CSQ:", 0);
}

static const char* resetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   return "power-on or EN pin";
    case ESP_RST_SW:        return "software restart";
    case ESP_RST_PANIC:     return "PANIC (crash)";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:       return "WATCHDOG";
    case ESP_RST_DEEPSLEEP: return "deep-sleep wake";
    case ESP_RST_BROWNOUT:  return "BROWN-OUT (the supply sagged, modem peaks?)";
    default:                return "other";
  }
}

static uint32_t batteryMv() {
  uint32_t acc = 0;
  for (int i = 0; i < 8; ++i) acc += analogReadMilliVolts(BAT_ADC_PIN);
  return acc / 8 * 2;
}

static bool s_modemOk = false;
static bool s_simOk = false;

static void startModem() {
  SerialAT.begin(MODEM_UART_BAUD, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);
  const char* how = nullptr;
  uint32_t t = millis();
  // An ESP32 reset does not power-cycle the modem (VBUS keeps its rail up): the factory firmware or an
  // earlier run may have left it running. Shut it down first, so that the start below is a real one.
  if (answers(3000)) {
    Serial.println("[modem] already running (factory firmware or an earlier run): AT+CPOF first, to test a real start");
    at("AT+CPOF", 10000);
    for (const uint32_t t0 = millis(); millis() - t0 < 10000 && answers(300);) wait(500);
    if (answers(300)) {
      Serial.println("[modem] still answering: long PWRKEY press");
      pwrkey(MODEM_PWRKEY_OFF_MS);
    }
    wait(MODEM_OFF_SETTLE_MS);
    Serial.println(answers(1000) ? "[modem] COULD NOT shut it down" : "[modem] off");
  }
  if (answers(300)) {
    how = "it would not shut down, so this run cannot test the start";
  } else {
    Serial.println("[modem] silent: PWRKEY press");
    pwrkey(MODEM_PWRKEY_ON_MS);
    t = millis();
    if (answers(MODEM_BOOT_WAIT_MS)) {
      how = "PWRKEY alone, first press";
    } else {
      Serial.println("[modem] still silent after 15 s: second PWRKEY press");
      pwrkey(MODEM_PWRKEY_ON_MS);
      t = millis();
      if (answers(MODEM_BOOT_WAIT_MS)) {
        how = "PWRKEY alone, second press";
      } else {
        Serial.println("[modem] still silent: LilyGO's sequence, RESET pulse then PWRKEY");
        digitalWrite(MODEM_RESET_PIN, !MODEM_RESET_LEVEL);
        wait(100);
        digitalWrite(MODEM_RESET_PIN, MODEM_RESET_LEVEL);
        wait(2600);
        digitalWrite(MODEM_RESET_PIN, !MODEM_RESET_LEVEL);
        pwrkey(MODEM_PWRKEY_ON_MS);
        t = millis();
        if (answers(MODEM_BOOT_WAIT_MS + 5000)) how = "LilyGO's sequence only (build the firmware with -DMODEM_START_LILYGO_SEQUENCE=1)";
      }
    }
  }
  if (!how) {
    Serial.println("[modem] NO ANSWER at all: modem, UART pins or power sequence to check");
    return;
  }
  s_modemOk = true;
  Serial.printf("[modem] answers: %s (%u ms after the last action)\n", how, static_cast<unsigned>(millis() - t));
  at("ATE0");
  at("ATI");
  at("AT+CGMR");
}

static void checkSim() {
  for (const uint32_t t0 = millis(); millis() - t0 < CELL_SIM_TIMEOUT_MS;) {
    at("AT+CPIN?", 3000, false);
    if (s_resp.indexOf("READY") >= 0) {
      s_simOk = true;
      break;
    }
    if (s_resp.indexOf("SIM PIN") >= 0 || s_resp.indexOf("PUK") >= 0) break;
    wait(1000);
  }
  Serial.printf("[sim] %s\n", s_resp.c_str());
  if (s_simOk) {
    at("AT+CICCID", 3000, false);
    const int p = s_resp.indexOf("+ICCID:");
    Serial.printf("[sim] READY, ICCID read (%d characters, not shown)\n",
                  p >= 0 ? static_cast<int>(s_resp.length()) - p - 8 : 0);
  } else if (s_resp.indexOf("SIM PIN") >= 0) {
    Serial.println("[sim] the SIM asks for its PIN: remove the PIN in a phone (this program never sends one)");
  } else if (s_resp.indexOf("PUK") >= 0) {
    Serial.println("[sim] the SIM is PUK-locked");
  } else {
    Serial.println("[sim] NOT READY: no SIM seen, or seated the wrong way");
  }
}

static void network() {
  at("AT+CNMP=38");                                         // LTE only, as the firmware does
  at(String("AT+CGDCONT=1,\"IP\",\"") + CELL_APN + "\"");
  Serial.println("[lte] waiting for the registration (up to 2 min)");
  int last = -2;
  bool reg = false;
  uint32_t lastCsq = 0;
  for (const uint32_t t0 = millis(); millis() - t0 < CELL_REG_TIMEOUT_MS + 30000;) {
    const int st = regStat();
    if (st != last) {
      Serial.printf("[lte] %3u s: %s\n", static_cast<unsigned>((millis() - t0) / 1000), regText(st));
      last = st;
    }
    if (millis() - lastCsq >= 10000) {
      const int q = csq();
      Serial.printf("[lte] signal CSQ %d%s\n", q, q > 0 && q < 32 ? (String(" = ") + (-113 + 2 * q) + " dBm").c_str() : " (unknown)");
      lastCsq = millis();
    }
    if (st == 1 || st == 5) {
      reg = true;
      break;
    }
    if (st == 3) break;
    wait(2000);
  }
  if (!reg) {
    Serial.println("[lte] NOT REGISTERED");
    return;
  }
  at("AT+COPS?");
  at("AT+CSQ");
  at("AT+CPSI?");
  at("AT+CGATT?");
  at("AT+CGACT?");
  if (s_resp.indexOf("1,1") < 0) at("AT+CGACT=1,1", 30000);
  at("AT+CGPADDR=1");
  Serial.println("[data] one HTTP GET to http://example.com/");
  at("AT+HTTPTERM", 2000, false);                          // a session left open by an earlier run
  if (at("AT+HTTPINIT", 5000)) {
    at("AT+HTTPPARA=\"URL\",\"http://example.com/\"");
    if (at("AT+HTTPACTION=0", 5000)) {
      const String r = waitUrc("+HTTPACTION:", 40000);
      Serial.printf("[data] %s\n", r.length() ? r.c_str() : "no answer within 40 s");
    }
    at("AT+HTTPTERM");
  }
}

static void stopModem() {
  if (!s_modemOk) return;
  Serial.println("[modem] clean shutdown: AT+CPOF");
  at("AT+CPOF", 10000);
  for (const uint32_t t0 = millis(); millis() - t0 < 10000 && answers(300);) wait(500);
  wait(MODEM_OFF_SETTLE_MS);                               // manual: cut VBAT only once it is off
  SerialAT.end();
  pinMode(MODEM_TX_PIN, INPUT);                            // do not back-power it through its UART
  digitalWrite(MODEM_POWERON_PIN, LOW);
  Serial.println("[modem] off, rail cut (with USB plugged in, VBUS still feeds it)");
}

void setup() {
  // Our own pins at their safe level first (nothing is wired to them yet anyway).
  pinMode(CHARGE_EN_PIN, OUTPUT);
  digitalWrite(CHARGE_EN_PIN, LOW);
  pinMode(CAN_XCVR_PWR_PIN, OUTPUT);
  digitalWrite(CAN_XCVR_PWR_PIN, !CAN_XCVR_PWR_ON);
  pinMode(MODEM_PWRKEY_PIN, OUTPUT);
  digitalWrite(MODEM_PWRKEY_PIN, LOW);
  pinMode(MODEM_RESET_PIN, OUTPUT);
  digitalWrite(MODEM_RESET_PIN, !MODEM_RESET_LEVEL);
  Serial.begin(115200);
  delay(3000);                                             // time to open a serial monitor after the upload
  Serial.printf("\n=== e-2008 telemetry bring-up, built %s %s ===\n", __DATE__, __TIME__);
  Serial.printf("[board] reset reason: %s\n", resetReason());
  Serial.printf("[board] %s rev %d, %u MHz, flash %u MB\n", ESP.getChipModel(), ESP.getChipRevision(),
                static_cast<unsigned>(ESP.getCpuFreqMHz()), static_cast<unsigned>(ESP.getFlashChipSize() >> 20));
  Serial.printf("[battery] %u mV (with USB and no cell, this is the charger output)\n",
                static_cast<unsigned>(batteryMv()));

  // Modem and GPS rails: IO12 (a strapping pin, driven only now that the boot is over).
  pinMode(MODEM_DTR_PIN, OUTPUT);
  digitalWrite(MODEM_DTR_PIN, LOW);
  pinMode(MODEM_POWERON_PIN, OUTPUT);
  digitalWrite(MODEM_POWERON_PIN, HIGH);
  for (size_t i = 0; i < sizeof(kGsv) / sizeof(kGsv[0]); ++i) s_inView[i] = new TinyGPSCustom(s_gps, kGsv[i], 3);
  pinMode(GPS_WAKEUP_PIN, OUTPUT);
  digitalWrite(GPS_WAKEUP_PIN, HIGH);                      // L76K continuous mode
  SerialGPS.setRxBufferSize(2048);
  SerialGPS.begin(GPS_UART_BAUD, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  s_gpsStartMs = millis();
  wait(MODEM_RAIL_SETTLE_MS);
  Serial.printf("[gps] %u NMEA characters in the first %u s\n", static_cast<unsigned>(s_gps.charsProcessed()),
                static_cast<unsigned>(MODEM_RAIL_SETTLE_MS / 1000));

  startModem();
  if (s_modemOk) checkSim();
  if (s_simOk) network();

  Serial.println("[watch] a status line every 10 s for 10 min");
  for (const uint32_t t0 = millis(); millis() - t0 < kWatchMs;) {
    Serial.printf("[watch] %3u s, battery %u mV | ", static_cast<unsigned>((millis() - t0) / 1000),
                  static_cast<unsigned>(batteryMv()));
    if (s_simOk) {
      const int st = regStat();
      const int q = csq();
      Serial.printf("LTE %s, CSQ %d | ", regText(st), q);
    }
    gpsLine();
    wait(10000);
  }
  stopModem();
  digitalWrite(GPS_WAKEUP_PIN, LOW);                       // L76K standby
  Serial.println("=== bring-up done ===");
}

void loop() {
  wait(30000);
  Serial.printf("[idle] battery %u mV\n", static_cast<unsigned>(batteryMv()));
}
