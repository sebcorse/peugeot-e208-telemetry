// Passive CAN probe. The TWAI controller runs listen-only: no acknowledge. The error flags it can still send in
// that mode (ESP32 errata) go nowhere, as the transceiver's input is not wired (docs/hardware.md).
#pragma once
#include <stdint.h>

#include "can_raw.h"
#include "psa_can.h"

namespace can {

struct Snapshot {
  bool            driverOk;
  uint32_t        frames;      // any frame at all = bus awake
  bool            bmsSeen;     // 0x5C3 with a valid SOC = HV system up
  psa::BmsReading bms;
  bool            tempSeen;
  float           cabinC;
  uint32_t        listenMs;
};

// Gives up after probeMs if the bus is silent, otherwise listens up to windowMs.
// raw (optional): also keeps a copy of the frames it wants (canraw::init beforehand); with the HV up the
// listening then goes on until it holds them all, rawWindowMs at most.
// The transceiver must be powered (power::canTransceiver(true)).
Snapshot sniff(uint32_t probeMs, uint32_t windowMs, canraw::Frames* raw = nullptr, uint32_t rawWindowMs = 0);

}  // namespace can
