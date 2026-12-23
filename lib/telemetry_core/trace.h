// GPS trace kept between two reports. A point every gapS seconds at most, and only once the car has moved: sent
// with the next report, then cleared. Bounded, in memory and in data: when full, every other point is dropped
// (the first and the latest are kept) and the spacing doubles, up to maxGapS. Pure C++, unit-tested on the host.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "geo.h"

namespace trace {

struct Point {
  int64_t t;      // time() of the fix
  int32_t lat5;   // latitude in 1e-5 degree (about a metre)
  int32_t lon5;
};

static constexpr uint16_t kMaxPoints = 48;

struct Buffer {
  uint16_t n;
  uint16_t gapS;  // current spacing: baseGapS after a clear, doubled at each halving
  Point    p[kMaxPoints];
};

struct Config {
  uint16_t baseGapS;
  uint16_t maxGapS;
  float    minMoveM;    // moved at least this far, and at least twice the fix's rough accuracy
  float    stillKmh;    // below this speed (when known) the car is taken as stopped...
  float    stillMaxM;   // ...and a point needs this distance: GPS wander at a stop is no movement
};

inline void clear(Buffer& b, const Config& c) {
  b.n = 0;
  b.gapS = c.baseGapS;
}

inline int32_t toE5(double deg) { return static_cast<int32_t>(std::lround(deg * 1e5)); }

// Every other point dropped, the first and the latest kept; spacing doubled, capped at maxGapS.
inline void halve(Buffer& b, const Config& c) {
  uint16_t j = 0;
  for (uint16_t i = 0; i < b.n; i++) {
    if (i % 2 == 0 || i == b.n - 1) b.p[j++] = b.p[i];
  }
  b.n = j;
  const uint32_t g = static_cast<uint32_t>(b.gapS) * 2u;
  b.gapS = static_cast<uint16_t>(g > c.maxGapS ? c.maxGapS : g);
}

// Takes a fix as a point if it is due and the car has moved. Returns true if it was added.
inline bool add(Buffer& b, int64_t t, double lat, double lon, float accM, bool speedKnown, float speedKmh,
                const Config& c) {
  if (b.n > 0) {
    const Point& last = b.p[b.n - 1];
    if (t < last.t + b.gapS) return false;                    // too soon, or the clock went backwards
    const float d = geo::distanceM(last.lat5 / 1e5, last.lon5 / 1e5, lat, lon);
    const float minM = 2.0f * accM > c.minMoveM ? 2.0f * accM : c.minMoveM;
    if (d < minM) return false;                               // has not moved
    if (speedKnown && speedKmh < c.stillKmh && d < c.stillMaxM) return false;   // stopped: GPS wander
  }
  if (b.n >= kMaxPoints) halve(b, c);
  b.p[b.n++] = Point{t, toE5(lat), toE5(lon)};
  return true;
}

// The fastest pace between two points in a row, km/h. It tells a car that moves from one standing still under a roof,
// whose wandering GPS makes points too (never faster than 5 km/h that way in a garage, an hour and a half of it).
inline float fastestKmh(const Buffer& b) {
  float best = 0.0f;
  for (uint16_t i = 1; i < b.n; i++) {
    const Point& p = b.p[i - 1];
    const Point& q = b.p[i];
    if (q.t <= p.t) continue;
    const float kmh = geo::distanceM(p.lat5 / 1e5, p.lon5 / 1e5, q.lat5 / 1e5, q.lon5 / 1e5) * 3.6f /
                      static_cast<float>(q.t - p.t);
    if (kmh > best) best = kmh;
  }
  return best;
}

// The clock was set or rebased: the stored times follow, as the state's (stateShiftTimestamps).
inline void shift(Buffer& b, int64_t deltaS) {
  for (uint16_t i = 0; i < b.n; i++) b.p[i].t += deltaS;
}

// Memory read back after a power loss holds garbage: count, spacing, coordinates or order out of place.
inline bool plausible(const Buffer& b, const Config& c) {
  if (b.n > kMaxPoints || b.gapS < c.baseGapS || b.gapS > c.maxGapS) return false;
  for (uint16_t i = 0; i < b.n; i++) {
    const Point& q = b.p[i];
    if (q.lat5 < -9000000 || q.lat5 > 9000000 || q.lon5 < -18000000 || q.lon5 > 18000000) return false;
    if (i > 0 && q.t < b.p[i - 1].t) return false;
  }
  return true;
}

// The report's "trk" value: [[seconds before now, lat, lon], ...], oldest first, 5 decimals (written
// from the integers: exact). "[]" when empty. Returns the length written, 0 if cap is too small.
inline size_t writeJson(char* out, size_t cap, const Buffer& b, int64_t now) {
  if (out == nullptr || cap < 3) return 0;
  size_t len = 0;
  auto put = [&](int w) -> bool {
    if (w < 0 || static_cast<size_t>(w) >= cap - len) return false;
    len += static_cast<size_t>(w);
    return true;
  };
  auto e5 = [&](int32_t v) -> bool {
    const uint32_t a = v < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(v)) : static_cast<uint32_t>(v);
    return put(snprintf(out + len, cap - len, "%s%lu.%05lu", v < 0 ? "-" : "",
                        static_cast<unsigned long>(a / 100000u), static_cast<unsigned long>(a % 100000u)));
  };
  if (!put(snprintf(out, cap, "["))) return 0;
  for (uint16_t i = 0; i < b.n; i++) {
    const Point& q = b.p[i];
    const long long age = now > q.t ? static_cast<long long>(now - q.t) : 0LL;
    if (!put(snprintf(out + len, cap - len, i == 0 ? "[%lld," : ",[%lld,", age))) return 0;
    if (!e5(q.lat5) || !put(snprintf(out + len, cap - len, ",")) || !e5(q.lon5)) return 0;
    if (!put(snprintf(out + len, cap - len, "]"))) return 0;
  }
  if (!put(snprintf(out + len, cap - len, "]"))) return 0;
  return len;
}

}  // namespace trace
