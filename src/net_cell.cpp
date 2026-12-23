#include "net_cell.h"

#include <Arduino.h>
#include <string.h>

#include "board.h"
#include "ca_roots.h"
#include "config.h"
#include "diag_lte.h"
#include "log.h"
#include "power.h"
#include "secrets_select.h"
#include "switch_on.h"

#include <TinyGsmClient.h>   // TINY_GSM_MODEM_A7670 comes from platformio.ini

namespace netcell {

static TinyGsm s_modem(SerialAT);
static bool    s_uartOpen = false;
static bool    s_answered = false;   // the modem has answered since it was started
static bool    s_caSeen = false;     // ...and its CA file was seen
static bool    s_session = false;    // registered with its data connection open, since up() and until down()
static bool    s_keyPressed = false; // up() pressed the key to start it (down() needs it if it never answered)...
static uint32_t s_keyAtMs = 0;       // ...the latest time

static void pwrkeyPulse(uint32_t ms) {
  digitalWrite(MODEM_PWRKEY_PIN, HIGH);
  delay(ms);
  digitalWrite(MODEM_PWRKEY_PIN, LOW);
}

static void pressToStart() {
  pwrkeyPulse(MODEM_PWRKEY_ON_MS);
  s_keyAtMs = millis();
  s_keyPressed = true;
}

bool powered() { return s_uartOpen; }
bool connected() { return s_session; }

// AT+NETOPEN? read to its end. TinyGSM's getNetworkActive() returns at "+NETOPEN: 1" and leaves the final OK unread:
// the next command would take it for its own answer, the one after that the answer to this one, and so on. AT+HTTPINIT
// then "fails" on the ERROR of the AT+HTTPTERM sent before it.
static bool dataOpen() {
  const bool open = s_modem.getNetworkActive();
  if (open) s_modem.waitResponse(500UL);
  return open;
}

// setNetworkActive() waits only 1 s for "+NETOPEN: 0" and starts with NETCLOSE: let a slow open finish (polling
// AT+NETOPEN?) before trying again.
static bool openData(uint32_t t0, uint32_t budgetMs) {
  bool pdp = false;
  for (int attempt = 0; attempt < 2 && !pdp && millis() - t0 < budgetMs; ++attempt) {
    pdp = s_modem.setNetworkActive(CELL_APN, false);
    for (const uint32_t ts = millis(); !pdp && millis() - ts < CELL_NETOPEN_WAIT_MS && millis() - t0 < budgetMs;) {
      delay(1000);
      pdp = dataOpen();
    }
  }
  return pdp;
}

// The session kept up since the previous report: does the modem still answer, is it still registered, is its data
// connection still open? In a dead zone the modem stays on and looks for the network by itself: only a short wait
// here, the next report tries again.
static Status resume(uint32_t budgetMs, uint32_t answerMs) {
  Status st{false, false, 99, -1, "silent", 0};
  const uint32_t t0 = millis();
  while (SerialAT.available()) SerialAT.read();   // what the modem said meanwhile, or too late for the last report
  if (!s_modem.testAT(answerMs)) {
    s_session = false;                 // hung, or switched off by itself: down(), then from scratch
    st.ms = millis() - t0;
    return st;
  }
  delay(50);
  while (SerialAT.available()) SerialAT.read();   // busy a moment ago: one answer per question put meanwhile
  st.stage = "register";
  for (;;) {
    const RegStatus r = s_modem.getRegistrationStatus();
    st.reg = static_cast<int>(r);
    if (r == REG_OK_HOME || r == REG_OK_ROAMING) break;
    if (millis() - t0 >= CELL_RESUME_REG_MS || millis() - t0 >= budgetMs) {
      st.ms = millis() - t0;
      return st;
    }
    delay(1000);
  }
  st.registered = true;
  st.csq = s_modem.getSignalQuality();
  st.stage = "pdp";
  st.up = dataOpen() || openData(t0, budgetMs);
  if (st.up) st.stage = "up";
  st.ms = millis() - t0;
  return st;
}

Status up(uint32_t budgetMs, uint32_t answerMs) {
  if (s_session) return resume(budgetMs, answerMs);
  Status st{false, false, 99, -1, "boot", 0};
  const uint32_t t0 = millis();
  auto expired = [&](uint32_t stageStart, uint32_t stageMaxMs) {
    return millis() - t0 >= budgetMs || millis() - stageStart >= stageMaxMs;
  };

  switchon::step(switchon::kModemStart);   // the rail may be up already: the GPS window (src/switch_on.h)
  diag::step(diagcore::kUart);       // diagnostic build: breadcrumbs before each step (no-ops otherwise)
  SerialAT.setRxBufferSize(2048);    // HTTPREAD bursts (firmware download over LTE)
  SerialAT.begin(MODEM_UART_BAUD, SERIAL_8N1, MODEM_RX_PIN, MODEM_TX_PIN);
  s_uartOpen = true;
#if DIAG_LTE
  diag::railOn();                    // the switch-on of a trial: variant, threshold, fast sampling
#else
  power::modemRailOn();
#endif
  diag::step(diagcore::kRailSettle);
  delay(MODEM_RAIL_SETTLE_MS);
  switchon::step(switchon::kModemStart);   // after the rail's own step, if it went up here
  pinMode(MODEM_DTR_PIN, OUTPUT);
  digitalWrite(MODEM_DTR_PIN, LOW);
  power::outRelease(MODEM_PWRKEY_PIN, LOW);

  // VBUS also powers the modem rail: the module may already be running.
  diag::step(diagcore::kPwrkey);
  if (!s_modem.testAT(300)) {
#if MODEM_START_LILYGO_SEQUENCE
    // LilyGO's examples: a RESET pulse, which starts the module at its first power-up only, then
    // PWRKEY. The SIMCom manual forbids pulling both one after the other: bench fallback only.
    power::outRelease(MODEM_RESET_PIN, !MODEM_RESET_LEVEL);
    delay(100);
    digitalWrite(MODEM_RESET_PIN, MODEM_RESET_LEVEL);
    delay(2600);
    digitalWrite(MODEM_RESET_PIN, !MODEM_RESET_LEVEL);
#endif
    pressToStart();
  }

  // Manual: UART ready 11.1 s typ. after PWRKEY. A second press only after MODEM_BOOT_WAIT_MS of
  // silence: an earlier one could hit a module still booting.
  diag::step(diagcore::kBoot);
  uint32_t stage = millis();
  uint32_t lastPress = millis();
  bool pressedAgain = false;
  while (!s_modem.testAT(1000)) {
    if (expired(stage, CELL_BOOT_TIMEOUT_MS)) { st.ms = millis() - t0; return st; }
    if (!pressedAgain && millis() - lastPress >= MODEM_BOOT_WAIT_MS) {
      pressToStart();
      lastPress = millis();
      pressedAgain = true;
    }
  }
  s_answered = true;
  switchon::step(switchon::kModemOn);

  st.stage = "sim";
  diag::step(diagcore::kSim);
  stage = millis();
  while (s_modem.getSimStatus(2000) != SIM_READY) {
    if (expired(stage, CELL_SIM_TIMEOUT_MS)) { st.ms = millis() - t0; return st; }
    delay(500);
  }

  diag::step(diagcore::kSetup);
#if CELL_LTE_ONLY
  s_modem.setNetworkMode(MODEM_NETWORK_LTE);   // AT+CNMP=38
#endif
  s_modem.setNetworkAPN(CELL_APN);             // AT+CGDCONT=1,"IP","<APN>"

  st.stage = "register";
  diag::step(diagcore::kRegister);
  stage = millis();
  for (;;) {
    const RegStatus r = s_modem.getRegistrationStatus();
    st.reg = static_cast<int>(r);
    if (r == REG_OK_HOME || r == REG_OK_ROAMING) break;
    if (r == REG_DENIED) { st.ms = millis() - t0; return st; }
    // REG_SMS_ONLY: no data with this APN/plan (LilyGO issue #307). Kept waiting until the timeout
    // in case it is transient; the back-off then spaces the next attempts.
    if (expired(stage, CELL_REG_TIMEOUT_MS)) { st.ms = millis() - t0; return st; }
    delay(1000);
  }
  st.registered = true;
  st.csq = s_modem.getSignalQuality();
#if DIAG_LTE
  {
    // The modem's own reading of its supply (the rail behind Q8), registered and idle.
    s_modem.sendAT(GF("+CBC"));
    String r;
    if (s_modem.waitResponse(2000UL, r) == 1) diag::noteCbc(diagcore::parseCbcMv(r.c_str()));
  }
#endif

  st.stage = "pdp";
  diag::step(diagcore::kPdp);
  const bool pdp = openData(t0, budgetMs);
  st.ms = millis() - t0;
  if (!pdp) return st;
  s_session = true;
  st.up = true;
  st.stage = "up";
  return st;
}

// ------------------------------------------------------------------ server authentication
// The HTTP service uses SSL context 0 (AT+HTTPPARA "SSLCFG" defaults to 0). AT+CSSLCFG settings are
// not saved by the modem: they are set before every POST. The CA file is kept in the modem's flash.

// 1: the CA file is there. 0: an answer without it. -1: no answer, nothing known.
static int caFileListed() {
  while (SerialAT.available()) SerialAT.read();
  s_modem.sendAT(GF("+CCERTLIST"));
  String list;
  if (s_modem.waitResponse(5000UL, list) == 0) return -1;
  return list.indexOf("\"" CA_FILE_NAME "\"") >= 0 ? 1 : 0;
}

// AT+CCERTDOWN takes up to 10240 bytes, but "every packet data should be no larger than 3072 bytes"
// (A76XX AT manual V1.12, 19.2.2): the 5.3 kB bundle goes out in 1 kB pieces.
static bool caFileDownload() {
  const size_t len = strlen(kCaRootsPem);
  s_modem.sendAT(GF("+CCERTDOWN=\"" CA_FILE_NAME "\","), len);
  // An ERROR does not end the wait: late, from an older command, it would leave the modem waiting for the file, deaf to
  // every command.
  if (s_modem.waitResponse(10000UL, GF(">"), NULL) != 1) return false;
  for (size_t off = 0; off < len; off += 1024) {
    const size_t n = len - off < 1024 ? len - off : 1024;
    SerialAT.write(reinterpret_cast<const uint8_t*>(kCaRootsPem) + off, n);
    SerialAT.flush();
    delay(20);
  }
  return s_modem.waitResponse(10000UL) == 1;
}

// Looked for once per start of the modem. Sent again only when the modem answers three times in a row without it: on the
// road, the late OK of an older command looks like an empty list.
static bool caFileReady() {
  int listed = caFileListed();
  for (uint8_t i = 0; listed == 0 && i < 2; ++i) {
    delay(500);
    listed = caFileListed();
  }
  if (listed == 0) {
    LOGF("LTE: CA file %s missing, downloading it to the modem (%u bytes)", CA_FILE_NAME,
         static_cast<unsigned>(strlen(kCaRootsPem)));
    if (caFileDownload()) listed = caFileListed();
    if (listed != 1) LOGF("LTE: CA file download failed");
  }
  return listed == 1;
}

static bool sslSetupVerified() {
  if (!s_caSeen) s_caSeen = caFileReady();
  if (!s_caSeen) return false;
  // authmode 1: the server chain must end at one of our roots. ignorelocaltime 1 (the modem default):
  // validity dates are not checked, the modem clock is never set.
  s_modem.sendAT(GF("+CSSLCFG=\"cacert\",0,\"" CA_FILE_NAME "\""));
  if (s_modem.waitResponse(5000UL) != 1) return false;
  s_modem.sendAT(GF("+CSSLCFG=\"authmode\",0,1"));
  if (s_modem.waitResponse(5000UL) != 1) return false;
  s_modem.sendAT(GF("+CSSLCFG=\"ignorelocaltime\",0,1"));
  return s_modem.waitResponse(5000UL) == 1;
}

int httpsPostJson(const char* url, const char* json) {
  diag::step(diagcore::kHttps);
  if (!s_modem.https_begin()) return -1;
  if (!sslSetupVerified()) {
    // Never fall back to an unauthenticated session: nothing is sent.
    LOGF("LTE: server authentication could not be set up, nothing sent");
    s_modem.https_end();
    return -2;
  }
  int code = -1;
  if (s_modem.https_set_url(url)) {
    // Bounded: the modem default connect timeout is 120 s. (The fork writes RESPTO with the receive
    // value, hence the same 20 s for both.)
    s_modem.https_set_timeout(30, 20, 20);
    s_modem.https_set_content_type("application/json");
    code = s_modem.https_post(json, strlen(json));
  }
  s_modem.https_end();
  return code;
}

int httpsGet(const char* url, uint32_t from, uint32_t to, uint32_t* len) {
  diag::step(diagcore::kOta);
  if (len != nullptr) *len = 0;
  if (!s_modem.https_begin()) return -1;
  if (!sslSetupVerified()) {
    LOGF("LTE: server authentication could not be set up, no download");
    s_modem.https_end();
    return -2;
  }
  if (!s_modem.https_set_url(url)) {
    s_modem.https_end();
    return -1;
  }
  s_modem.https_set_timeout(30, 20, 20);
  if (to >= from && to != 0) {
    char range[40];
    snprintf(range, sizeof(range), "bytes=%lu-%lu", static_cast<unsigned long>(from),
             static_cast<unsigned long>(to));
    if (!s_modem.https_add_header("Range", range)) {
      s_modem.https_end();
      return -1;
    }
  }
  size_t l = 0;
  const int code = s_modem.https_get(&l);
  if (len != nullptr) *len = static_cast<uint32_t>(l);
  return code;   // the session stays open for httpsRead(); httpsDone() closes it
}

int httpsRead(uint32_t offset, uint8_t* buf, uint32_t n) {
  s_modem.sendAT(GF("+HTTPREAD="), offset, ',', n);
  if (s_modem.waitResponse(5000UL) != 1) return 0;                 // OK, then the data segments
  uint32_t got = 0;
  for (;;) {
    if (s_modem.waitResponse(15000UL, GF("+HTTPREAD: ")) != 1) return 0;
    const String line = SerialAT.readStringUntil('\n');
    const long segment = line.toInt();
    if (segment <= 0) break;                                        // "+HTTPREAD: 0": end
    if (got + static_cast<uint32_t>(segment) > n) return 0;         // more than asked: lost sync
    if (SerialAT.readBytes(buf + got, segment) != static_cast<size_t>(segment)) return 0;
    got += static_cast<uint32_t>(segment);
  }
  return static_cast<int>(got);
}

void httpsDone() { s_modem.https_end(); }

#if NETCELL_BENCH_API
String benchAt(const char* cmd, uint32_t timeoutMs) {
  s_modem.sendAT(cmd);
  String out;
  s_modem.waitResponse(timeoutMs, out);
  out.trim();
  return out;
}
#endif

// For the switch-off only: a plain command, true if the modem answers OK. TinyGSM handles by itself the "+CIPEVENT" of
// a network that closes meanwhile: requests of its own, up to a minute of waiting, and the answer expected here lost.
static bool plainAt(const char* cmd, uint32_t ms) {
  while (SerialAT.available()) SerialAT.read();
  SerialAT.print(cmd);
  SerialAT.print("\r\n");
  String got;
  for (const uint32_t t0 = millis(); millis() - t0 < ms; delay(5)) {
    while (SerialAT.available()) got += static_cast<char>(SerialAT.read());
    if (got.indexOf("OK\r") >= 0) return true;
  }
  return false;
}

// The switch-off. Two rules from the SIMCom manual: never cut the supply of a modem that runs (that can damage its
// flash), and the key starts a modem that is off, or on its way off: it would be cut in the middle of its start. So:
//   - AT+CPOF, whose answer may take MODEM_CPOF_MAX_MS (it stores its data and leaves the network first): nothing else
//     is sent meanwhile, a late OK could pass for the answer to that;
//   - no answer and the modem still answers AT: the command again, it may have been lost. After two, the key. After
//     an OK the key only if it still answers MODEM_OFF_WAIT_MS later, far beyond the manual: on its way off, it would
//     start again. The key once at most between the commands: after it, MODEM_BOOT_MAX_MS for the modem to show it
//     started again (then one more command);
//   - the supply cut once it is silent three times in a row, and long enough after the latest order: MODEM_CPOF_MAX_MS
//     after a command it accepted (a modem still on may be deaf for a while), MODEM_BOOT_MAX_MS after the key or a
//     command left unanswered (it may be restarting); then MODEM_OFF_SETTLE_MS more. Nothing works: cut all the same;
//   - silent from the start: if it worked, the key first (hung, or off by itself); if up() gave up while it started,
//     never the key, and MODEM_BOOT_MAX_MS from up()'s latest press.
void down() {
  const bool ran = s_answered;
  const bool starting = !ran && s_keyPressed;   // up() gave up before its first answer: it may still be starting
  s_session = s_answered = s_caSeen = s_keyPressed = false;
  switchon::step(switchon::kModemOff);
  diag::step(diagcore::kPowerOff);
  if (s_uartOpen) {
    // Bounded, and never cut short by the cycle's deadline: its key could start the modem again.
    const uint32_t startMs = millis();
    if (power::secondsLeft() < MODEM_OFF_MAX_S) power::extendDeadline(MODEM_OFF_MAX_S);
    bool answers = false;
    for (uint8_t i = 0; i < 3 && !answers; ++i) answers = plainAt("AT", 300);
    if (!answers && ran) {
      // It worked, and is silent now. Hung: a long press on PWRKEY stops it, and it stays silent. Switched off by
      // itself (the press starts it) or restarting: it ends up answering, and is then switched off by command.
      LOGF("LTE: the modem no longer answers, switched off with its key");
      pwrkeyPulse(MODEM_PWRKEY_OFF_MS);
      for (const uint32_t tk = millis(); !answers && millis() - tk < MODEM_BOOT_MAX_MS;) answers = plainAt("AT", 1000);
    }
    uint8_t orders = 0;                                  // AT+CPOF sent
    bool accepted = false;                               // the latest one answered OK
    bool pressed = false;                                // the key, here
    bool keyLast = starting;                             // ...after the latest command, or up()'s still unanswered
    bool due = answers;                                  // an order to give
    uint32_t orderAt = starting ? s_keyAtMs : millis();
    uint8_t silent = 0;
    while (millis() - startMs < (MODEM_OFF_MAX_S - 15) * 1000u) {
      if (due) {
        due = false;
        silent = 0;
        orderAt = millis();
        if (!accepted && orders < (pressed ? 3 : 2)) {   // the command, once more after the key
          orders++;
          keyLast = false;
          accepted = plainAt("AT+CPOF", MODEM_CPOF_MAX_MS);
        } else {
          LOGF("LTE: the modem does not switch off by command, switched off with its key");
          pwrkeyPulse(MODEM_PWRKEY_OFF_MS);
          orderAt = millis();                            // from its release
          pressed = keyLast = true;
          accepted = false;
        }
      }
      if (plainAt("AT", 300)) {
        silent = 0;
        const bool late = millis() - orderAt >= MODEM_OFF_WAIT_MS;
        if (!accepted && orders < (pressed ? 3 : 2)) due = true;     // lost, or not given yet: the command
        else if (!pressed && (!accepted || late)) due = true;        // two lost, or OK but still on: the key
        else if (late) break;                                        // nothing works: cut all the same
        delay(200);
        continue;
      }
      uint32_t quietMs = 0;                                          // nothing asked of it here
      if (keyLast || (orders > 0 && !accepted)) quietMs = MODEM_BOOT_MAX_MS;   // it may be starting again
      else if (orders > 0) quietMs = MODEM_CPOF_MAX_MS;              // accepted: it may stay deaf that long
      if (++silent >= 3 && millis() - orderAt >= quietMs) break;
    }
    // SIMCom manual: switch off with AT+CPOF or PWRKEY, cut VBAT only once the shutdown is over
    // (2 s typ.), never as a way to switch off: that can damage the module's flash.
    delay(MODEM_OFF_SETTLE_MS);
    SerialAT.end();
    s_uartOpen = false;
  }
  pinMode(MODEM_TX_PIN, INPUT);    // do not back-power the unpowered modem through its UART
  pinMode(MODEM_DTR_PIN, INPUT);
  diag::step(diagcore::kRailOff);
  power::modemSafe();
}

}  // namespace netcell
