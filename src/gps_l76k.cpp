#include "gps_l76k.h"

#include <Arduino.h>
#include <stdlib.h>
#include <string.h>
#include <TinyGPS++.h>

#include "board.h"
#include "config.h"
#include "geo.h"
#include "power.h"

namespace gps {

static TinyGPSPlus s_nmea;

// GSV sentences (satellites in view), parsed beside TinyGPS++, which ignores them.
struct SkyStats {
  char    line[96];
  uint8_t len;
  uint8_t view[6];       // per talker: GP, GL, GA, GB/BD, GQ, other
  uint8_t strong[6];     // per talker, satellites >= 30 dB-Hz in the current GSV group
  uint8_t snrMax;
};
static SkyStats s_sky;

static int talkerIndex(const char* l) {
  if (l[1] == 'G' && l[2] == 'P') return 0;
  if (l[1] == 'G' && l[2] == 'L') return 1;
  if (l[1] == 'G' && l[2] == 'A') return 2;
  if ((l[1] == 'G' && l[2] == 'B') || (l[1] == 'B' && l[2] == 'D')) return 3;
  if (l[1] == 'G' && l[2] == 'Q') return 4;
  return 5;
}

// $xxGSV,total,num,inView,{prn,elev,az,snr}x(1..4)[,signalId]*cs
static void parseGsv(const char* l) {
  if (l[0] != '$' || l[3] != 'G' || l[4] != 'S' || l[5] != 'V' || l[6] != ',') return;
  const int t = talkerIndex(l);
  int field = 0;
  const char* p = l;
  while (*p != '\0' && *p != '*') {
    if (*p == ',') {
      ++field;
      const bool empty = p[1] == ',' || p[1] == '*' || p[1] == '\0';
      const int v = atoi(p + 1);
      if (field == 2 && v == 1) s_sky.strong[t] = 0;      // first sentence of a new group
      if (field == 3 && !empty && v >= 0 && v < 100) s_sky.view[t] = static_cast<uint8_t>(v);
      if ((field == 7 || field == 11 || field == 15 || field == 19) && !empty && v >= 0 && v < 100) {
        if (v > s_sky.snrMax) s_sky.snrMax = static_cast<uint8_t>(v);
        if (v >= 30 && s_sky.strong[t] < 99) s_sky.strong[t]++;
      }
    }
    ++p;
  }
}

static void encode(char c) {
  s_nmea.encode(c);
  if (c == '$') s_sky.len = 0;
  if (c == '\r' || c == '\n') {
    if (s_sky.len > 0) {
      s_sky.line[s_sky.len] = '\0';
      parseGsv(s_sky.line);
      s_sky.len = 0;
    }
    return;
  }
  if (s_sky.len < sizeof(s_sky.line) - 1) s_sky.line[s_sky.len++] = c;
}

static void feed() {
  while (SerialGPS.available()) encode(static_cast<char>(SerialGPS.read()));
}

static void fillDiag(Fix& f, uint32_t chars0) {
  f.chars = s_nmea.charsProcessed() - chars0;
  uint32_t view = 0;
  for (uint8_t v : s_sky.view) view += v;
  f.view = static_cast<uint8_t>(view > 255 ? 255 : view);
  uint32_t strong = 0;
  for (uint8_t v : s_sky.strong) strong += v;
  f.strong = static_cast<uint8_t>(strong > 255 ? 255 : strong);
  f.snrMax = s_sky.snrMax;
  if (!f.valid && s_nmea.satellites.isValid()) {
    const uint32_t used = s_nmea.satellites.value();
    f.sats = static_cast<uint8_t>(used > 255 ? 255 : used);
  }
}

// UTC of the sentence just parsed, if its date and time came with it (both fresh): the clock's source
// without Wi-Fi. TinyGPS++ keeps the last values; age() says how old they are.
static void fillTime(Fix& f) {
  if (!s_nmea.date.isValid() || !s_nmea.time.isValid()) return;
  const uint32_t age = s_nmea.time.age();
  if (age > 1500 || s_nmea.date.age() > 1500) return;
  const int64_t t = geo::utcEpoch(s_nmea.date.year(), s_nmea.date.month(), s_nmea.date.day(),
                                  s_nmea.time.hour(), s_nmea.time.minute(), s_nmea.time.second());
  if (t < 0) return;
  f.utc = t + static_cast<int64_t>((age + 500) / 1000);
  f.utcValid = true;
}

void start() {
  power::gpsRun(true);
  SerialGPS.setRxBufferSize(4096);   // > 2 s of NMEA at 9600 baud: a CAN listen window, unread
  memset(&s_sky, 0, sizeof(s_sky));
  SerialGPS.begin(GPS_UART_BAUD, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
}

// Sentences received before this call would look fresh to the parser, with a position and a time of up to a session ago.
// The one it is in the middle of is given up ('$' starts a new one): its first half and the second half of a later one
// make a sentence that passes the checksum once in 256, with a position hundreds of km off.
void drop() {
  while (SerialGPS.available()) SerialGPS.read();
  encode('$');
  s_nmea.location.lat();                        // reading clears isUpdated()
  s_nmea.speed.value();
}

Fix acquire(uint32_t timeoutMs) {
  Fix f{false, 0.0, 0.0, false, 0.0f, 0.0f, 0, 0, 0, 0, 0, 0, false, 0};
  const uint32_t t0 = millis();
  drop();
  memset(&s_sky, 0, sizeof(s_sky));
  const uint32_t chars0 = s_nmea.charsProcessed();
  while (millis() - t0 < timeoutMs) {
    while (SerialGPS.available()) {
      encode(static_cast<char>(SerialGPS.read()));
      if (!s_nmea.location.isUpdated()) continue;
      const double lat = s_nmea.location.lat();   // reading clears isUpdated()
      const double lon = s_nmea.location.lng();
      const double hdop = s_nmea.hdop.isValid() ? s_nmea.hdop.hdop() : 99.0;
      const uint32_t sats = s_nmea.satellites.isValid() ? s_nmea.satellites.value() : 0;
      if (!s_nmea.location.isValid() || hdop > GPS_MAX_HDOP || sats < 4) continue;
      f.valid = true;
      f.lat = lat;
      f.lon = lon;
      f.accM = static_cast<float>(hdop * 5.0);
      f.sats = static_cast<uint8_t>(sats > 255 ? 255 : sats);
      // The first accepted fix often comes from GGA, which carries no speed: wait for the next RMC
      // (1 Hz) rather than report 0 km/h for a moving car.
      for (const uint32_t ts = millis(); !s_nmea.speed.isUpdated() && millis() - ts < 1500;) {
        feed();
        delay(10);
      }
      f.speedValid = s_nmea.speed.isUpdated() && s_nmea.speed.isValid();
      f.speedKmh = f.speedValid ? static_cast<float>(s_nmea.speed.kmph()) : 0.0f;
      f.waitedMs = millis() - t0;
      fillDiag(f, chars0);
      fillTime(f);
      return f;
    }
    delay(10);
  }
  f.waitedMs = millis() - t0;
  fillDiag(f, chars0);
  return f;
}

bool poll(Fix& out) {
  feed();
  if (!s_nmea.location.isUpdated()) return false;
  const double lat = s_nmea.location.lat();     // reading clears isUpdated()
  const double lon = s_nmea.location.lng();
  const double hdop = s_nmea.hdop.isValid() ? s_nmea.hdop.hdop() : 99.0;
  const uint32_t sats = s_nmea.satellites.isValid() ? s_nmea.satellites.value() : 0;
  if (!s_nmea.location.isValid() || hdop > GPS_MAX_HDOP || sats < 4) return false;
  out.valid = true;
  out.lat = lat;
  out.lon = lon;
  out.accM = static_cast<float>(hdop * 5.0);
  out.sats = static_cast<uint8_t>(sats > 255 ? 255 : sats);
  out.speedValid = s_nmea.speed.isValid() && s_nmea.speed.age() < 3000;
  out.speedKmh = out.speedValid ? static_cast<float>(s_nmea.speed.kmph()) : 0.0f;
  fillTime(out);
  return true;
}

uint32_t chars() { return s_nmea.charsProcessed(); }

void stop() {
  SerialGPS.end();
  pinMode(GPS_TX_PIN, INPUT);
  power::gpsRun(false);
}

}  // namespace gps
