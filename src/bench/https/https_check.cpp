// 4G HTTPS check on the bench: the webhook POST with server authentication, through the firmware's own
// code (src/net_cell.cpp), plus two cases that must be refused if the modem really checks the server:
//   1. the real webhook (WEBHOOK_URL, Let's Encrypt): must answer 2xx. The payload has "v": 0, so Home
//      Assistant answers 200 but its automation ignores it: tele/e2008/state is not touched.
//   2. https://www.google.com/ (Google Trust Services, not one of our roots): must fail. An HTTP status
//      such as 405 would mean the certificate was not checked.
//   3. the webhook's server by its IP address: it presents a certificate for another name (its default one,
//      same roots). A failure means the modem also checks the host name; an HTTP status means it checks the
//      chain only.
// The modem's SSL context 0 and its certificate files are printed at the end. The URL is never printed
// (the webhook id is a secret), nor the server's address.
//   pio run -e https-check -t upload   then   pio device monitor
#include <Arduino.h>

#include "board.h"
#include "config.h"
#include "net_cell.h"
#include "power.h"
#include "secrets_select.h"

static const char* kProbe = "{\"v\":0,\"test\":\"https-check\"}";

static const char* verdict(int code, bool mustPass) {
  const bool http = code >= 100 && code < 600;
  if (mustPass) return code >= 200 && code < 300 ? "OK" : "FAILED";
  return http ? "ACCEPTED (not checked)" : "REFUSED (checked)";
}

// Host part of an https:// URL.
static String hostOf(const char* url) {
  String u(url);
  const int start = u.indexOf("://") + 3;
  const int end = u.indexOf('/', start);
  return u.substring(start, end < 0 ? u.length() : end);
}

void setup() {
  power::earlyBoot(true);
  Serial.begin(115200);
  delay(300);
  Serial.println("\n=== https check ===");

  const netcell::Status st = netcell::up(150000);
  Serial.printf("LTE: %s after %u ms, stage %s, CSQ %d\n", st.up ? "up" : "DOWN",
                static_cast<unsigned>(st.ms), st.stage, st.csq);
  if (!st.up) {
    netcell::down();
    return;
  }

  int c = netcell::httpsPostJson(WEBHOOK_URL, kProbe);
  Serial.printf("[1] webhook, our server:         %d -> %s\n", c, verdict(c, true));

  c = netcell::httpsPostJson("https://www.google.com/", kProbe);
  Serial.printf("[2] www.google.com, other CA:    %d -> %s\n", c, verdict(c, false));

  const String host = hostOf(WEBHOOK_URL);
  const String dns = netcell::benchAt(("+CDNSGIP=\"" + host + "\"").c_str(), 20000);
  const int q2 = dns.lastIndexOf('"');
  const int q1 = q2 > 0 ? dns.lastIndexOf('"', q2 - 1) : -1;
  if (q1 >= 0 && dns.indexOf("+CDNSGIP: 1") >= 0) {
    const String ip = dns.substring(q1 + 1, q2);
    c = netcell::httpsPostJson(("https://" + ip + "/").c_str(), kProbe);
    Serial.printf("[3] same server by IP, wrong name: %d -> %s\n", c, verdict(c, false));
  } else {
    Serial.println("[3] DNS lookup failed, test skipped");
  }

  Serial.printf("SSL context 0: %s\n", netcell::benchAt("+CSSLCFG=0", 5000).c_str());
  Serial.printf("certificate files: %s\n", netcell::benchAt("+CCERTLIST", 5000).c_str());
  netcell::down();
  Serial.println("=== done, modem off ===");
}

void loop() { delay(1000); }
