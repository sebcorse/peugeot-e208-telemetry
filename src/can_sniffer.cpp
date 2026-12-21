#include "can_sniffer.h"

#include <Arduino.h>
#include <driver/twai.h>
#include <math.h>

#include "board.h"
#include "config.h"
#include "log.h"

namespace can {

Snapshot sniff(uint32_t probeMs, uint32_t windowMs, canraw::Frames* raw, uint32_t rawWindowMs) {
  Snapshot s{};
  s.bms = psa::BmsReading{false, NAN, false, NAN};
  s.cabinC = NAN;

  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT(static_cast<gpio_num_t>(CAN_TX_PIN),
                                                        static_cast<gpio_num_t>(CAN_RX_PIN),
                                                        TWAI_MODE_LISTEN_ONLY);
  g.tx_queue_len = 0;          // listen-only: nothing is ever queued for transmission
  g.rx_queue_len = 64;
  const twai_timing_config_t t = TWAI_TIMING_CONFIG_500KBITS();
  const twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();   // any frame proves "awake"

  if (twai_driver_install(&g, &t, &f) != ESP_OK) {
    LOGF("CAN: driver install failed");
    return s;
  }
  if (twai_start() != ESP_OK) {
    twai_driver_uninstall();
    LOGF("CAN: start failed");
    return s;
  }
  s.driverOk = true;

  const uint32_t t0 = millis();
  twai_message_t m;
  for (;;) {
    const uint32_t elapsed = millis() - t0;
    if (s.frames == 0 && elapsed >= probeMs) break;                 // silent bus: asleep
    // With the HV up and raw frames wanted, the window stretches to rawWindowMs until they are all in.
    const bool stretch = raw != nullptr && s.bmsSeen && rawWindowMs > windowMs;
    if (elapsed >= (stretch ? rawWindowMs : windowMs)) break;
    const bool rawDone = raw == nullptr || canraw::complete(*raw);
    if (s.bmsSeen && (CABIN_TEMP_CAN_ID == 0 || s.tempSeen) && rawDone) break;  // got all we want
    if (twai_receive(&m, pdMS_TO_TICKS(20)) != ESP_OK) continue;
    s.frames++;
    if (m.extd || m.rtr) continue;
    if (raw != nullptr) canraw::offer(*raw, m.identifier, m.data_length_code, m.data);
    if (m.identifier == psa::kBmsFrameId) {
      const psa::BmsReading r = psa::decodeBms(m.data, m.data_length_code);
      if (r.socValid) {
        s.bmsSeen = true;
        s.bms = r;
      }
    } else if (CABIN_TEMP_CAN_ID != 0 && m.identifier == CABIN_TEMP_CAN_ID) {
      const float c = psa::decodeCabinTemp(m.data, m.data_length_code);
      if (!isnan(c)) {
        s.tempSeen = true;
        s.cabinC = c;
      }
    }
  }
  s.listenMs = millis() - t0;
  twai_stop();
  twai_driver_uninstall();
  return s;
}

}  // namespace can
