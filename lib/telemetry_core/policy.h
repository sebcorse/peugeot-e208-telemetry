// Decision rules of a wake cycle. Pure C++, no Arduino dependency: unit-tested on the host.
#pragma once
#include <cmath>
#include <cstdint>

namespace policy {

// What the CAN probe saw. Awake = traffic but no 0x5C3 (ignition only, doors...);
// HvUp = 0x5C3 broadcast, i.e. the car is Ready or charging, so its DC/DC holds the 12 V.
enum class Bus : uint8_t { Asleep = 0, Awake = 1, HvUp = 2 };

inline const char* busName(Bus b) {
  switch (b) {
    case Bus::Asleep: return "asleep";
    case Bus::Awake:  return "awake";
    case Bus::HvUp:   return "hv";
  }
  return "?";
}

struct Config {
  float    socDeltaPct;
  uint32_t heartbeatS;
  uint32_t sleepAsleepS;
  uint32_t sleepStillS;
  uint32_t sleepMovingS;
  uint32_t sleepChargingS;
  float    movingKmh;
  float    chargeTempMinC;
  float    chargeTempMaxC;
  uint32_t cellBackoffBaseS;
  uint32_t cellBackoffMaxS;
  uint16_t batStopMv;            // charge ceiling: buck off from here up (~80 %)
  uint16_t batStartMv;           // buck allowed again below this (~70 %)
  uint16_t batLowMv;             // below: no 4G, and wakes spaced out (sleepLowS)
  uint32_t lowChargeS;           // ...unless the car has been charging us for this long
  uint32_t sleepLowS;
  uint32_t idleGapS;             // car awake or asleep again without HV: reports at least this far apart...
  uint32_t idleGapLongS;         // ...then this far, after idleReportsFast of them in a row
  uint8_t  idleReportsFast;
};

// Charge the 18650 only while the car is active (HV up) AND the cabin temperature is in range. Temperature
// unknown (frame not decoded yet): the guard falls back to the bus rule.
inline bool chargeAllowed(Bus bus, float cabinTempC, const Config& c) {
  if (bus != Bus::HvUp) return false;
  if (std::isnan(cabinTempC)) return true;
  return cabinTempC >= c.chargeTempMinC && cabinTempC <= c.chargeTempMaxC;
}

// Charge ceiling: fill the cell up to batStopMv, then leave it until it falls below batStartMv. The band
// (filling) is kept across wakes, not read back from the buck: a fill cut short by the car going to sleep goes
// on at the next HV window. Readings are taken with the buck cut.
// vbatMv == 0 is an ADC failure: no information, the band stays as it was.
inline bool nextFilling(bool filling, uint16_t vbatMv, const Config& c) {
  if (vbatMv == 0) return filling;
  if (vbatMv >= c.batStopMv) return false;
  if (vbatMv < c.batStartMv) return true;
  return filling;
}

// Our buck goes on when the car supplies us and the cell is below its ceiling. An unreadable battery
// does not block the charge: the CN3065 still stops at 4.2 V on its own.
inline bool wantCharge(bool carSupplies, bool filling, uint16_t vbatMv) {
  return carSupplies && (filling || vbatMv == 0);
}

// 4G allowed by the cell. The modem draws its peaks from the cell even while it charges: below batLowMv, only
// once the car has been charging it for lowChargeS.
inline bool cellAllows4g(uint16_t vbatMv, bool carCharging, uint32_t chargingForS, const Config& c) {
  return vbatMv == 0 || vbatMv >= c.batLowMv || (carCharging && chargingForS >= c.lowChargeS);
}

// Rescue charge: the car parked for weeks and the cell low, our buck goes on from the car's 12 V (always present
// at the OBD port) although the car is asleep. An empty cell would be the end: our buck's EN is off by default
// and only a running ESP32 raises it, so the box would never charge again without USB.
// Bounded, for the car's 12 V battery: maxS each time (2 h at 500 mA: about 0.45 Ah from it), minGapS between
// two starts. Around midday (UTC hours), as the cabin temperature is unknown then: Li-ion must not be charged
// below 0 degC. Clock never set: any time.
struct RescueConfig {
  uint16_t startMv;              // at rest, on lowWakes wakes in a row
  uint16_t stopMv;
  uint32_t maxS;
  uint32_t minGapS;
  uint8_t  lowWakes;
  uint8_t  fromHourUtc;          // starts from this hour...
  uint8_t  toHourUtc;            // ...to this one, excluded
};

struct Rescue {
  bool     on;
  uint8_t  lowWakes;             // wakes in a row that read below startMv
  uint16_t count;                // since the last clean start
  uint32_t startedAt;            // time() of the last start, 0 = none
};

// Call once per wake with the battery read at rest. Returns true while our buck must stay on for it.
inline bool rescueStep(Rescue& r, Bus bus, uint16_t vbatMv, bool clockSet, int64_t now, const RescueConfig& c) {
  const uint32_t t = now > 0 ? static_cast<uint32_t>(now) : 1u;
  if (bus == Bus::HvUp) {        // the car is on: the normal charge rule takes over
    r.on = false;
    r.lowWakes = 0;
    return false;
  }
  if (r.on) {
    // A clock that went backwards ends it too: its length is no longer known.
    if (t < r.startedAt || t - r.startedAt >= c.maxS || (vbatMv != 0 && vbatMv >= c.stopMv)) r.on = false;
    return r.on;
  }
  if (vbatMv == 0) return false;                        // unreadable: no information
  if (vbatMv >= c.startMv) {
    r.lowWakes = 0;
    return false;
  }
  if (r.lowWakes < 250) r.lowWakes++;
  if (r.lowWakes < c.lowWakes) return false;
  if (r.startedAt != 0 && t >= r.startedAt && t - r.startedAt < c.minGapS) return false;
  if (clockSet) {
    const uint32_t hour = (t / 3600u) % 24u;
    if (hour < c.fromHourUtc || hour >= c.toHourUtc) return false;
  }
  r.on = true;
  r.startedAt = t;
  if (r.count < 0xFFFF) r.count++;
  return true;
}

struct PublishState {
  bool     everPublished;
  bool     pending;              // an earlier publish failed
  Bus      bus;
  Bus      busAtLastPublish;
  bool     locationChanged;      // home <-> away since the previous wake
  bool     socKnown;
  float    soc;
  bool     socPublishedKnown;
  float    socAtLastPublish;
  uint32_t sinceLastPublishS;
  bool     carOn;                // the module stays awake while the car is on: a cycle every minute
  uint8_t  idleReports;          // reports in a row for the bus waking or falling asleep, without HV
};

// Publish only when something changed, plus a heartbeat so that a silent module shows.
// Parked, the module looks every minute: a bus that keeps waking up and falling asleep without the HV would then
// cost a report a minute. Those are spaced out (idleGapS, then idleGapLongS); the HV going up or down is still
// published at once.
// While the car is on the module stays awake and runs a cycle every minute: a SOC change alone is then published
// at most every sleepMovingS (10 min). Leaving home, coming back, the car switching on or off are published at
// once.
inline bool shouldPublish(const PublishState& s, const Config& c) {
  if (!s.everPublished || s.pending) return true;
  if (s.locationChanged) return true;                   // left home, or came back
  if (s.bus != s.busAtLastPublish) {                    // the car woke up or went to sleep
    if (s.bus == Bus::HvUp || s.busAtLastPublish == Bus::HvUp) return true;
    if (s.sinceLastPublishS >= (s.idleReports < c.idleReportsFast ? c.idleGapS : c.idleGapLongS)) return true;
  }
  if (s.sinceLastPublishS >= c.heartbeatS) return true;
  if (s.socKnown) {
    if (!s.socPublishedKnown) return true;
    if (std::fabs(s.soc - s.socAtLastPublish) >= c.socDeltaPct &&
        (!s.carOn || s.sinceLastPublishS >= c.sleepMovingS)) {
      return true;
    }
  }
  return false;
}

// A link is brought up when there is something to publish, and whenever the HV system is up without
// a GPS already running: the car may be driving, so where it is has to be checked (the GPS window
// comes with the LTE session). With the GPS running for the whole time the car is on, it tells.
inline bool shouldBringLinkUp(bool publish, Bus bus, bool gpsRunning) {
  return publish || (bus == Bus::HvUp && !gpsRunning);
}

// Car on: HV up, i.e. 0x5C3 broadcast. The car then supplies the module, which stays awake between cycles, its
// GPS running, instead of deep-sleeping.
inline bool stayAwake(Bus bus, bool batteryCritical) { return bus == Bus::HvUp && !batteryCritical; }

// Reports in a row for the bus waking up or falling asleep, without HV: counts them for shouldPublish().
inline uint8_t nextIdleReports(uint8_t n, Bus bus, Bus busAtLastPublish) {
  if (bus == Bus::HvUp) return 0;
  if (bus == busAtLastPublish || busAtLastPublish == Bus::HvUp) return n;   // heartbeat, or just parked
  return n < 250 ? static_cast<uint8_t>(n + 1) : n;
}

// Exponential back-off of 4G attempts without coverage: base, 2x base, 4x base... capped.
// No back-off while our buck is on: the energy then comes from the car.
inline bool cellAttemptAllowed(bool chargeOn, uint8_t failStreak, uint32_t sinceLastAttemptS,
                               const Config& c) {
  if (chargeOn || failStreak == 0) return true;
  const unsigned shift = failStreak > 16 ? 15u : static_cast<unsigned>(failStreak - 1);
  uint64_t wait = static_cast<uint64_t>(c.cellBackoffBaseS) << shift;
  if (wait > c.cellBackoffMaxS) wait = c.cellBackoffMaxS;
  return sinceLastAttemptS >= wait;
}

// carSupplies = chargeAllowed(): the same 10 min whether our buck is on or held off by the ceiling, so that a
// charging car is followed at the same pace, and the buck goes off within 10 min of the car falling asleep.
// cellLow: below batLowMv and nothing charging it. Fewer wakes, so that it lasts until the next drive.
inline uint32_t nextSleepS(Bus bus, bool carSupplies, bool away, bool speedKnown, float speedKmh, bool cellLow,
                           const Config& c) {
  if (carSupplies) return c.sleepChargingS;
  if (cellLow) return c.sleepLowS;
  if (bus == Bus::Asleep) return c.sleepAsleepS;
  if (bus == Bus::HvUp && away && (!speedKnown || speedKmh >= c.movingKmh)) return c.sleepMovingS;
  return c.sleepStillS;
}

}  // namespace policy
