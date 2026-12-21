#include "net_wifi.h"

#include <Arduino.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <string.h>
#include <time.h>

#include "config.h"
#include "log.h"
#include "secrets_select.h"
#include "state.h"

namespace netwifi {

static WiFiClient   s_tcp;
static PubSubClient s_mqtt(s_tcp);
static const char*  s_expected = nullptr;
static size_t       s_expectedLen = 0;
static bool         s_echoed = false;
static String*      s_manifest = nullptr;   // where to store the OTA manifest, while it is awaited
static bool         s_manifestSeen = false;

static void staMode() {
  WiFi.persistent(false);   // never rewrite the credentials in flash at every wake
  WiFi.mode(WIFI_STA);
}

static bool scanOnce(uint8_t channel) {
  const int16_t n = WiFi.scanNetworks(false, false, false, WIFI_SCAN_MS_PER_CHAN, channel, WIFI_SSID);
  int best = -1;
  for (int i = 0; i < n; ++i) {
    if (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best)) best = i;
  }
  if (best >= 0) {
    memcpy(g_st.bssid, WiFi.BSSID(best), sizeof(g_st.bssid));
    g_st.channel = WiFi.channel(best);
    g_st.wifiCacheValid = true;
  }
  WiFi.scanDelete();
  return best >= 0;
}

bool homeVisible(bool fullScanOnMiss) {
  staMode();
  const uint8_t cached = g_st.wifiCacheValid ? static_cast<uint8_t>(g_st.channel) : 0;   // 0 = all
  if (scanOnce(cached)) return true;
  if (cached != 0 && fullScanOnMiss) return scanOnce(0);
  return false;
}

bool connect(uint32_t timeoutMs) {
  staMode();
  const uint32_t t0 = millis();
  if (g_st.wifiCacheValid) {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD, g_st.channel, g_st.bssid, true);
  } else {
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  }
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) delay(20);
  if (WiFi.status() != WL_CONNECTED) {
    g_st.wifiCacheValid = false;
    LOGF("Wi-Fi: SSID seen but join failed (status %d)", static_cast<int>(WiFi.status()));
    return false;
  }
  LOGF("Wi-Fi: joined in %lu ms, RSSI %d dBm", static_cast<unsigned long>(millis() - t0),
       static_cast<int>(WiFi.RSSI()));
  return true;
}

int8_t rssi() { return static_cast<int8_t>(WiFi.RSSI()); }

static void onMessage(char* topic, uint8_t* payload, unsigned int len) {
  if (s_manifest != nullptr && strcmp(topic, MQTT_TOPIC_OTA) == 0) {
    s_manifest->reserve(len);
    *s_manifest = "";
    for (unsigned int i = 0; i < len; ++i) *s_manifest += static_cast<char>(payload[i]);
    s_manifestSeen = true;
    return;
  }
  if (s_expected != nullptr && len == s_expectedLen && memcmp(payload, s_expected, len) == 0) {
    s_echoed = true;
  }
}

bool publish(const char* topic, const char* payload, String* otaManifest) {
  s_mqtt.setServer(MQTT_HOST, MQTT_PORT);
  s_mqtt.setBufferSize(3328);   // the state with a full GPS trace and the raw CAN frames: ~2.5 KB
  s_mqtt.setSocketTimeout(5);
  s_mqtt.setCallback(onMessage);
  if (!s_mqtt.connect(MQTT_CLIENT_ID)) {   // no login: the broker must let the box write tele/#
    LOGF("MQTT: connect failed (state %d)", s_mqtt.state());
    return false;
  }
  bool ok = s_mqtt.publish(topic, payload, true);
  if (ok) {
    // QoS 0 only says the bytes reached lwIP. The broker sends the retained message back on
    // subscribe, and it is ours only if it got it: that is the delivery check.
    s_expected = payload;
    s_expectedLen = strlen(payload);
    s_echoed = false;
    if (s_mqtt.subscribe(topic)) {
      const uint32_t t0 = millis();
      while (!s_echoed && s_mqtt.connected() && millis() - t0 < MQTT_ECHO_TIMEOUT_MS) {
        s_mqtt.loop();
        delay(10);
      }
    }
    ok = s_echoed;
    s_expected = nullptr;
  }
  if (ok && otaManifest != nullptr) {
    *otaManifest = "";
    s_manifest = otaManifest;
    s_manifestSeen = false;
    if (s_mqtt.subscribe(MQTT_TOPIC_OTA)) {
      const uint32_t t0 = millis();
      while (!s_manifestSeen && s_mqtt.connected() && millis() - t0 < OTA_MANIFEST_WAIT_MS) {
        s_mqtt.loop();
        delay(10);
      }
    }
    s_manifest = nullptr;
  }
  s_mqtt.disconnect();
  delay(20);
  s_tcp.stop();
  LOGF("MQTT: %s %s (%u bytes)", topic, ok ? "delivered" : "NOT confirmed", static_cast<unsigned>(strlen(payload)));
  return ok;
}

bool syncClock(uint32_t timeoutMs) {
  const int64_t before = static_cast<int64_t>(time(nullptr));
  const uint32_t t0 = millis();
  g_st.clockAttempted = true;
  g_st.lastClockAttemptAt = before;
  sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  configTime(0, 0, NTP_SERVER);
  // Reading COMPLETED resets the status to RESET (esp_sntp.h): keep the value read in the loop.
  sntp_sync_status_t status = SNTP_SYNC_STATUS_RESET;
  while (millis() - t0 < timeoutMs) {
    status = sntp_get_sync_status();
    if (status == SNTP_SYNC_STATUS_COMPLETED) break;
    delay(20);
  }
  sntp_stop();
  if (status != SNTP_SYNC_STATUS_COMPLETED) {
    LOGF("NTP: no answer from %s", NTP_SERVER);
    return false;
  }
  const int64_t after = static_cast<int64_t>(time(nullptr));
  const int64_t delta = after - before - static_cast<int64_t>((millis() - t0) / 1000);
  stateShiftTimestamps(delta);
  g_st.clockSynced = true;
  g_st.lastClockSyncAt = after;
  LOGF("NTP: clock set, stored timestamps shifted by %lld s", static_cast<long long>(delta));
  return true;
}

void off() {
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
}

}  // namespace netwifi
