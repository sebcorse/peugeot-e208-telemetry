// 4G link: SIMCom A7670G on LTE, HTTPS POST to the Home Assistant webhook.
// The modem is fully powered off between sessions (registered, a Cat-1 module still draws ~2 mA). While the car moves
// and supplies us, one session lasts for several reports.
#pragma once
#include <stdint.h>
#if NETCELL_BENCH_API
#include <Arduino.h>   // String
#endif

namespace netcell {

struct Status {
  bool        up;
  bool        registered;
  int16_t     csq;     // 0..31, 99 = unknown
  int         reg;     // last RegStatus seen
  const char* stage;   // where it stopped: boot (or silent), sim, register, pdp, up
  uint32_t    ms;
};

// Power on, SIM, LTE registration, PDP context. Session already up: only checks it, and mends the data connection. A
// session that failed there stays up (connected()) unless the modem no longer answers, for answerMs.
Status up(uint32_t budgetMs, uint32_t answerMs = 3000);
bool   powered();                                     // modem supplied: down() is due before any sleep
bool   connected();                                   // session open
// HTTP status; -1 on failure, -2 if server authentication could not be set up (nothing sent then).
// The server certificate must chain to one of the ISRG roots of include/ca_roots.h.
int    httpsPostJson(const char* url, const char* json);
// HTTPS GET (same server authentication as the POST), bytes [from, to] only if to > 0. Returns the HTTP
// status (206 for a range, -1 failure, -2 authentication not set up); *len = body bytes kept by the
// modem. Then httpsRead() the body in pieces, and httpsDone().
int    httpsGet(const char* url, uint32_t from, uint32_t to, uint32_t* len);
int    httpsRead(uint32_t offset, uint8_t* buf, uint32_t n);   // bytes read, 0 on failure
void   httpsDone();
void   down();                                        // AT+CPOF, rail off, pins held

#if NETCELL_BENCH_API
String benchAt(const char* cmd, uint32_t timeoutMs);  // bench programs only: raw AT command, reply text
#endif

}  // namespace netcell
