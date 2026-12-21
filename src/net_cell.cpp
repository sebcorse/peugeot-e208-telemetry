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

#include <TinyGsmClient.h>   // TINY_GSM_MODEM_A7670 comes from platformio.ini

namespace netcell {

static TinyGsm s_modem(SerialAT);
static bool    s_uartOpen = false;

static void pwrkeyPulse(uint32_t ms) {
  digitalWrite(MODEM_PWRKEY_PIN, HIGH);
  delay(ms);
  digitalWrite(MODEM_PWRKEY_PIN, LOW);
}

Status up(uint32_t budgetMs) {
  Status st{false, 99, -1, "boot", 0};
  const uint32_t t0 = millis();
  auto expired = [&](uint32_t stageStart, uint32_t stageMaxMs) {
    return millis() - t0 >= budgetMs || millis() - stageStart >= stageMaxMs;
  };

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
    pwrkeyPulse(MODEM_PWRKEY_ON_MS);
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
      pwrkeyPulse(MODEM_PWRKEY_ON_MS);
      lastPress = millis();
      pressedAgain = true;
    }
  }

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
  st.csq = s_modem.getSignalQuality();
#if DIAG_LTE
  {
    // The modem's own reading of its supply (the rail behind Q8), registered and idle.
    s_modem.sendAT(GF("+CBC"));
    String r;
    if (s_modem.waitResponse(2000UL, r) == 1) diag::noteCbc(diagcore::parseCbcMv(r.c_str()));
  }
#endif

  // setNetworkActive() waits only 1 s for "+NETOPEN: 0" and starts with NETCLOSE: let a slow open
  // finish (polling AT+NETOPEN?) before trying again.
  st.stage = "pdp";
  diag::step(diagcore::kPdp);
  bool pdp = false;
  for (int attempt = 0; attempt < 2 && !pdp && !expired(t0, budgetMs); ++attempt) {
    pdp = s_modem.setNetworkActive(CELL_APN, false);
    for (const uint32_t ts = millis(); !pdp && millis() - ts < CELL_NETOPEN_WAIT_MS && !expired(t0, budgetMs);) {
      delay(1000);
      pdp = s_modem.getNetworkActive();
    }
  }
  st.ms = millis() - t0;
  if (!pdp) return st;
  st.up = true;
  st.stage = "up";
  return st;
}

// ------------------------------------------------------------------ server authentication
// The HTTP service uses SSL context 0 (AT+HTTPPARA "SSLCFG" defaults to 0). AT+CSSLCFG settings are
// not saved by the modem: they are set before every POST. The CA file is kept in the modem's flash.

static bool caFilePresent() {
  s_modem.sendAT(GF("+CCERTLIST"));
  String list;
  if (s_modem.waitResponse(5000UL, list) != 1) return false;
  return list.indexOf("\"" CA_FILE_NAME "\"") >= 0;
}

// AT+CCERTDOWN takes up to 10240 bytes, but "every packet data should be no larger than 3072 bytes"
// (A76XX AT manual V1.12, 19.2.2): the 5.3 kB bundle goes out in 1 kB pieces.
static bool caFileDownload() {
  const size_t len = strlen(kCaRootsPem);
  s_modem.sendAT(GF("+CCERTDOWN=\"" CA_FILE_NAME "\","), len);
  if (s_modem.waitResponse(10000UL, GF(">")) != 1) return false;
  for (size_t off = 0; off < len; off += 1024) {
    const size_t n = len - off < 1024 ? len - off : 1024;
    SerialAT.write(reinterpret_cast<const uint8_t*>(kCaRootsPem) + off, n);
    SerialAT.flush();
    delay(20);
  }
  return s_modem.waitResponse(10000UL) == 1;
}

static bool sslSetupVerified() {
  if (!caFilePresent()) {
    LOGF("LTE: CA file %s missing, downloading it to the modem (%u bytes)", CA_FILE_NAME,
         static_cast<unsigned>(strlen(kCaRootsPem)));
    if (!caFileDownload() || !caFilePresent()) {
      LOGF("LTE: CA file download failed");
      return false;
    }
  }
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

void down() {
  diag::step(diagcore::kPowerOff);
  if (s_uartOpen) {
    if (s_modem.testAT(500)) s_modem.poweroff();         // AT+CPOF: clean detach, then shutdown
    const uint32_t t0 = millis();
    while (s_modem.testAT(300) && millis() - t0 < 8000) delay(200);
    if (s_modem.testAT(300)) pwrkeyPulse(MODEM_PWRKEY_OFF_MS);   // still answering: long press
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
