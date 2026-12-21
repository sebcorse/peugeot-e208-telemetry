// Home link: "at home" = the home SSID is seen by a directed scan. MQTT to the LAN broker.
#pragma once
#include <Arduino.h>   // String
#include <stdint.h>

namespace netwifi {

// Directed scan for the home SSID on the cached channel; on a miss, all channels if fullScanOnMiss
// (used to confirm a departure, so that one missed beacon does not trigger a GPS + 4G session).
bool   homeVisible(bool fullScanOnMiss);
bool   connect(uint32_t timeoutMs);         // uses the BSSID/channel found by homeVisible()
int8_t rssi();
// Retained publish, confirmed by the broker sending our own message back on subscribe. If otaManifest
// is given, the retained firmware manifest (MQTT_TOPIC_OTA) is read in the same session ("" if none).
bool   publish(const char* topic, const char* payload, String* otaManifest = nullptr);
bool   syncClock(uint32_t timeoutMs);       // SNTP; shifts the stored timestamps on success
void   off();

}  // namespace netwifi
