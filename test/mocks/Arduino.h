// Just enough of Arduino for src/main.cpp to run on the host against a simulated car (test/test_cycle).
#pragma once
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/time.h>
#include <time.h>

#define HIGH 1
#define LOW 0
// Memory kept across resets: saved and restored by the simulation, one process per boot.
#define RTC_NOINIT_ATTR
#define RTC_SLOW_ATTR

namespace sim {
uint32_t millisNow();             // since the boot
void     advance(uint32_t ms);    // simulated time goes by; may not return (reset, deadline)
int64_t  clockS();                // the ESP32's clock: 0 at power-on, then as the firmware sets it
void     setClockS(int64_t s);
void     logLine(const char* fmt, va_list ap);
[[noreturn]] void restart();
extern uint32_t cpuMhz;           // 240 at each boot
}  // namespace sim

inline uint32_t millis() { return sim::millisNow(); }
inline void     delay(uint32_t ms) { sim::advance(ms); }
inline uint32_t getCpuFrequencyMhz() { return sim::cpuMhz; }
inline bool     setCpuFrequencyMhz(uint32_t mhz) {
  sim::cpuMhz = mhz;
  return true;
}

class String : public std::string {
 public:
  using std::string::string;
};

struct SimSerial {
  void begin(unsigned long) {}
  void flush() {}
  void printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    sim::logLine(fmt, ap);
    va_end(ap);
  }
};
inline SimSerial Serial;

struct SimEsp {
  [[noreturn]] void restart() { sim::restart(); }
};
inline SimEsp ESP;

#define time(p) sim::clockS()
#define settimeofday(tv, tz) sim::setClockS((tv)->tv_sec)
