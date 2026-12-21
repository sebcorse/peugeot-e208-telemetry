// The GPS trace between two reports (lib/telemetry_core/trace.h), kept in RTC slow memory like the state:
// it survives the 1 s deep sleep hop between the cycles of a drive.
#pragma once
#include <stdint.h>

#include "trace.h"

trace::Buffer& traceStore();
const trace::Config& traceConfig();

void traceStoreLoadOrInit();
void traceStoreShift(int64_t deltaS);   // from stateShiftTimestamps
