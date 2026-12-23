// The state document, identical on both links: MQTT tele/e2008/state (home) and the HA webhook (4G).
#pragma once
#include "gps_l76k.h"
#include <stddef.h>
#include <stdint.h>

#include "can_raw.h"
#include "policy.h"

static constexpr int16_t kNoChargeTest = -32768;

struct PayloadIn {
  policy::Bus bus;
  bool        chargeOn;
  uint16_t    vbatMv;
  int16_t     chargeTestMv;   // rise of the cell with our buck on, the car asleep; kNoChargeTest if not done
  bool        atHome;
  bool        viaWifi;
  int16_t     signal;    // Wi-Fi RSSI in dBm, or cellular CSQ (0..31, 99 = unknown)
  bool        live;      // sent over a 4G session kept up since an earlier report (the car moves)
  int64_t     now;       // time() when the document is built
  uint32_t    awakeMs;
  const gps::Fix* gps;   // this wake's GPS attempt, nullptr if none (diagnostics)
  const canraw::Frames* can;   // raw CAN frames of this wake, nullptr or empty: no "can" field
};

// Builds the JSON from g_st, the GPS trace and the current wake. Returns its length, 0 if `cap` is too
// small.
size_t buildPayload(char* out, size_t cap, const PayloadIn& in);
