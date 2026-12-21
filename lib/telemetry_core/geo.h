// Home geofence and GPS time. Pure C++, no Arduino dependency: unit-tested on the host.
#pragma once
#include <cmath>
#include <cstdint>

namespace geo {

// Distance in metres between two WGS84 points: equirectangular approximation, within a metre over the
// few hundred metres the geofence works at, and within a few metres up to tens of kilometres.
inline float distanceM(double lat1, double lon1, double lat2, double lon2) {
  const double kRad = 3.14159265358979323846 / 180.0;
  const double x = (lon2 - lon1) * kRad * std::cos((lat1 + lat2) * 0.5 * kRad);
  const double y = (lat2 - lat1) * kRad;
  return static_cast<float>(6371000.0 * std::sqrt(x * x + y * y));
}

// Home with hysteresis: home once within enterM of the home point, away again only beyond leaveM, so
// that a fix wandering by a few tens of metres at the parking spot never flips it.
inline bool nextAtHome(bool atHome, float distM, float enterM, float leaveM) {
  if (distM <= enterM) return true;
  if (distM > leaveM) return false;
  return atHome;
}

// Days from 1970-01-01 to a proleptic Gregorian date (H. Hinnant, days_from_civil).
inline int64_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2 ? 1 : 0;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return static_cast<int64_t>(era) * 146097 + static_cast<int64_t>(doe) - 719468;
}

// UTC date and time from the GPS -> Unix time, or -1 if implausible: a receiver may send a default date before
// it has one (2080 for some), this firmware dates from 2026, and the core's 32-bit time_t ends in January 2038.
inline int64_t utcEpoch(int y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s) {
  if (y < 2026 || y > 2037 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 60) {
    return -1;
  }
  return daysFromCivil(y, mo, d) * 86400 + static_cast<int64_t>(h) * 3600 + static_cast<int64_t>(mi) * 60 +
         static_cast<int64_t>(s);
}

}  // namespace geo
