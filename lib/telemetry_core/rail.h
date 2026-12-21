// The modem rail's soft start (docs/modem-soft-start.md).
// IO12 switches the modem's capacitors (169 uF behind Q8) and the GPS supply (Q11) onto the output of the boost
// that also feeds the ESP32. After minutes off, the plain edge pulls that output under the brown-out threshold:
// on the 18650 alone, 11 brown-outs out of 11 after 10 min off. LilyGO's issue #61 raises IO12 for a few
// microseconds, a few times, first: each pulse lets Q8 pass a little charge, and the final edge then finds the
// capacitors partly charged. Measured on one V1.4 board, 18650 at 4.06-4.09 V at rest: 37 switch-ons out of 37
// after 10 min off, no brown-out; lowest reading of the cell 3.76-3.79 V during the pulses, 4.03-4.06 V at the
// final edge (through the ADC's 0.5 ms filter).
// Pure C++, no Arduino dependency: unit-tested on the host (test/test_core).
#pragma once
#include <cstdint>

namespace rail {

// IO12 high for these many microseconds, kGapMs apart; high for good kGapMs after the last one (~0.3 s in all).
constexpr uint8_t  kPulseUs[] = {2, 5, 10, 20, 20};
constexpr uint8_t  kPulses = sizeof(kPulseUs) / sizeof(kPulseUs[0]);
constexpr uint32_t kGapMs = 60;

}  // namespace rail
