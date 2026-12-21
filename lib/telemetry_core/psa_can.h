// Decoding of the Peugeot e-2008 and e-208 (PSA eCMP) CAN frames we listen to.
// Pure C++, no Arduino dependency: unit-tested on the host (test/test_core).
#pragma once
#include <cmath>
#include <cstdint>

namespace psa {

// HV battery frame, 500 kbit/s, OBD pins 6 (CAN-H) / 14 (CAN-L). Broadcast only while the HV
// system is up (Ready or charging): with the ignition alone, only body frames (0x4xx) are seen.
constexpr uint32_t kBmsFrameId = 0x5C3;

struct BmsReading {
  bool  socValid;
  float socPct;      // 0.0 .. 100.0
  bool  packVValid;
  float packV;       // HV pack voltage
};

// Layout checked on the car: "5C3 C5 00 09 CD 00 07 D0 00" -> 46.1 %, 394.0 V
//   SOC   = (((d2 & 0x03) << 8) | d3) * 0.1 %
//   Vpack = ((d0 << 3) | (d1 >> 5))   * 0.25 V
inline BmsReading decodeBms(const uint8_t* d, uint8_t dlc) {
  BmsReading r{false, NAN, false, NAN};
  if (d == nullptr || dlc < 4) return r;
  const uint16_t socRaw = static_cast<uint16_t>(((d[2] & 0x03u) << 8) | d[3]);
  const uint16_t vRaw = static_cast<uint16_t>((static_cast<uint16_t>(d[0]) << 3) | (d[1] >> 5));
  if (socRaw <= 1000u) {               // 0x3FF (102.3 %) and above: "not available"
    r.socValid = true;
    r.socPct = socRaw * 0.1f;
  }
  const float v = vRaw * 0.25f;
  if (v >= 200.0f && v <= 450.0f) {    // plausible pack voltage; outside = not available
    r.packVValid = true;
    r.packV = v;
  }
  return r;
}

// Cabin temperature: frame NOT identified yet. NAN until then.
inline float decodeCabinTemp(const uint8_t* /*d*/, uint8_t /*dlc*/) { return NAN; }

}  // namespace psa
