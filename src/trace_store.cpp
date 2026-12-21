#include "trace_store.h"

#include <Arduino.h>
#include <string.h>

#include "config.h"

// RTC_SLOW_ATTR (section .rtc.force_slow): kept through deep sleep, as the bootloader does not reload RTC
// memory on a deep sleep wake, and cleared by any other reset (a trace lost then is acceptable). That section
// comes after .rtc_noinit. RTC_NOINIT_ATTR here would be laid out between g_st and ESP-IDF's RTC time-keeping
// variables (s_esp_rtc_time_us, s_rtc_last_ticks, at the end of .rtc_noinit), and RTC_DATA_ATTR before g_st:
// either way a change of the trace's size would move memory that a software reset keeps, and an update would lose
// the state, or worse, the clock. Where they are (nm on the image): g_st 0x50000200, the clock's variables
// 0x500002e0 and 0x500002e8.
namespace {

constexpr uint32_t kTraceMagic = 0x7AC30001u;

struct Stored {
  uint32_t      magic;
  uint32_t      size;
  trace::Buffer buf;
};

RTC_SLOW_ATTR Stored s_trace;

const trace::Config kTraceConfig = {TRACE_GAP_S, TRACE_MAX_GAP_S, TRACE_MIN_MOVE_M, TRACE_STILL_KMH,
                                    TRACE_STILL_MAX_M};

}  // namespace

trace::Buffer& traceStore() { return s_trace.buf; }

const trace::Config& traceConfig() { return kTraceConfig; }

void traceStoreLoadOrInit() {
  if (s_trace.magic == kTraceMagic && s_trace.size == sizeof(Stored) && trace::plausible(s_trace.buf, kTraceConfig)) {
    return;
  }
  memset(&s_trace, 0, sizeof(s_trace));
  s_trace.magic = kTraceMagic;
  s_trace.size = sizeof(Stored);
  trace::clear(s_trace.buf, kTraceConfig);
}

void traceStoreShift(int64_t deltaS) { trace::shift(s_trace.buf, deltaS); }
