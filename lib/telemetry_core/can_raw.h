// Raw copies of chosen CAN frames. The report carries them as they are, and Home Assistant works out the
// odometer, the SOH and the temperatures from them (docs/can-frames.md): a wrong guess is then fixed in Home
// Assistant, without a firmware update.
// Pure C++, no Arduino dependency: unit-tested on the host (test/test_core).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace canraw {

constexpr uint8_t kMaxIds = 12;

// One slot per wanted identifier, in the order given to init(); dlc 0 = no frame yet.
struct Frames {
  uint8_t  nIds;
  uint8_t  seen;                 // slots holding a frame
  uint16_t ids[kMaxIds];
  uint8_t  dlc[kMaxIds];
  uint8_t  data[kMaxIds][8];
};

inline void init(Frames& r, const uint16_t* ids, uint8_t n) {
  r.nIds = n > kMaxIds ? kMaxIds : n;
  r.seen = 0;
  for (uint8_t i = 0; i < kMaxIds; i++) {
    r.ids[i] = (ids != nullptr && i < r.nIds) ? ids[i] : 0;
    r.dlc[i] = 0;
  }
}

// Keeps the frame if its identifier is one of ours: the latest one, except that a shorter frame never
// replaces a longer one (some identifiers come in two lengths). Returns true if kept.
inline bool offer(Frames& r, uint32_t id, uint8_t dlc, const uint8_t* d) {
  if (dlc == 0 || d == nullptr) return false;
  if (dlc > 8) dlc = 8;
  for (uint8_t i = 0; i < r.nIds; i++) {
    if (r.ids[i] != id) continue;
    if (dlc < r.dlc[i]) return false;
    if (r.dlc[i] == 0) r.seen++;
    r.dlc[i] = dlc;
    for (uint8_t k = 0; k < dlc; k++) r.data[i][k] = d[k];
    return true;
  }
  return false;
}

inline bool complete(const Frames& r) { return r.nIds > 0 && r.seen >= r.nIds; }

// {"552":"0080B12600C350FE","563":"00000000129680"} in the order of the identifiers (3 hex digits), the
// data bytes in upper-case hex; "{}" if none. Returns the length written, 0 if it does not fit in cap.
inline size_t writeJson(char* out, size_t cap, const Frames& r) {
  if (out == nullptr || cap == 0) return 0;
  size_t len = 0;
  auto put = [&](const char* fmt, unsigned v) -> bool {
    const int w = snprintf(out + len, cap - len, fmt, v);
    if (w < 0 || static_cast<size_t>(w) >= cap - len) return false;
    len += static_cast<size_t>(w);
    return true;
  };
  if (!put("{", 0)) return 0;
  bool first = true;
  for (uint8_t i = 0; i < r.nIds; i++) {
    if (r.dlc[i] == 0) continue;
    if (!put(first ? "\"%03X\":\"" : ",\"%03X\":\"", r.ids[i])) return 0;
    first = false;
    for (uint8_t k = 0; k < r.dlc[i]; k++) {
      if (!put("%02X", r.data[i][k])) return 0;
    }
    if (!put("\"", 0)) return 0;
  }
  if (!put("}", 0)) return 0;
  return len;
}

}  // namespace canraw
