// Quectel L76K: kept in Standby (WAKEUP low, RF off, ephemeris kept) except while a fix is wanted.
// Its supply is the modem rail (IO12): the caller switches the rail on before start() (power::gpsRailOn).
#pragma once
#include <stdint.h>

namespace gps {

struct Fix {
  bool     valid;
  double   lat;
  double   lon;
  bool     speedValid;   // speed comes from RMC; a fix from GGA alone has none
  float    speedKmh;
  float    accM;         // rough: HDOP x 5 m
  uint8_t  sats;         // satellites used (GGA), also without a fix
  uint32_t waitedMs;
  // Diagnostics of the attempt, fix or not: is the receiver talking, and what does the antenna hear?
  uint32_t chars;        // NMEA characters received (0: the receiver is silent, e.g. unpowered)
  uint8_t  view;         // satellites in view, all constellations (latest GSV of each)
  uint8_t  snrMax;       // best carrier-to-noise seen, dB-Hz (a cold start needs ~30 or more)
  uint8_t  strong;       // satellites at 30 dB-Hz or more (latest GSV group of each constellation)
  // UTC time of the fix (RMC/ZDA date and time, read with the fix): what sets the clock without Wi-Fi
  bool     utcValid;
  int64_t  utc;          // Unix time, seconds, at the moment the fix was accepted
};

void start();                      // WAKEUP high + UART; acquisition starts at once
Fix  acquire(uint32_t timeoutMs);  // first fresh fix with HDOP <= GPS_MAX_HDOP and >= 4 satellites
void stop();                       // back to Standby, held through deep sleep
// Receiver left running (car started): feeds what has arrived, never waits. True and `out` filled when
// a fresh fix passes the same checks as acquire(); speed only if an RMC came within the last 3 s.
bool poll(Fix& out);
void drop();                       // forgets what arrived unread, and is old by now: before polling after a 4G session
uint32_t chars();                  // NMEA characters read since the start of the program: does the receiver talk?

}  // namespace gps
