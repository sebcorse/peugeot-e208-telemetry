// Wi-Fi check on the bench: what the firmware does at a wake at home with WIFI_ENABLED, one step at a time,
// logged at 115200 baud (credentials and broker from include/secrets.h):
//   1. full scan: every network seen, channel and RSSI, the home SSID marked
//   2. directed scan of WIFI_SSID on all channels, as the firmware does on a cache miss
//   3. join and DHCP (the MAC is printed first: some networks want a reservation for it)
//   4. clock from NTP_SERVER
//   5. MQTT: retained publish on tele/e2008/bringup, delivery checked by the broker's echo, then the
//      retained message is cleared
// Then a status line every 10 s for 5 min, and Wi-Fi off.
//   pio run -e wifi-check -t upload   then   pio device monitor
#include <Arduino.h>
#include <PubSubClient.h>
#include <WiFi.h>
#include <esp_sntp.h>
#include <time.h>

#include "board.h"
#include "config.h"
#include "secrets_select.h"

static const char* kTopic = "tele/e2008/bringup";
static WiFiClient   s_tcp;
static PubSubClient s_mqtt(s_tcp);
static String       s_expected;
static bool         s_echoed = false;

static void onMessage(char*, uint8_t* payload, unsigned int len) {
  if (len == s_expected.length() && memcmp(payload, s_expected.c_str(), len) == 0) s_echoed = true;
}

// 18650 voltage (ADC behind the board's /2 divider); with USB plugged in and the cell charging, a little above
// the cell's resting voltage.
static uint32_t batteryMv() {
  uint32_t acc = 0;
  for (int i = 0; i < 8; ++i) acc += analogReadMilliVolts(BAT_ADC_PIN);
  return acc / 8 * 2;
}

static const char* authText(wifi_auth_mode_t a) {
  switch (a) {
    case WIFI_AUTH_OPEN:            return "open";
    case WIFI_AUTH_WPA_PSK:         return "WPA";
    case WIFI_AUTH_WPA2_PSK:        return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "WPA/WPA2";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "WPA2-Enterprise";
    case WIFI_AUTH_WPA3_PSK:        return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "WPA2/WPA3";
    default:                        return "other";
  }
}

static void fullScan() {
  Serial.println("[scan] all networks (2.4 GHz):");
  const int n = WiFi.scanNetworks(false, true);
  for (int i = 0; i < n; ++i) {
    const bool home = WiFi.SSID(i) == WIFI_SSID;
    Serial.printf("  %s ch %2d  %4d dBm  %-9s %s\n", home ? ">>" : "  ", WiFi.channel(i), WiFi.RSSI(i),
                  authText(WiFi.encryptionType(i)), WiFi.SSID(i).length() ? WiFi.SSID(i).c_str() : "(hidden)");
  }
  WiFi.scanDelete();
}

static bool directedScan() {
  const int n = WiFi.scanNetworks(false, false, false, WIFI_SCAN_MS_PER_CHAN, 0, WIFI_SSID);
  int best = -1;
  for (int i = 0; i < n; ++i)
    if (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best)) best = i;
  if (best >= 0)
    Serial.printf("[scan] directed scan: \"%s\" seen by %d access point(s), best %d dBm on channel %d\n", WIFI_SSID, n,
                  WiFi.RSSI(best), WiFi.channel(best));
  else
    Serial.printf("[scan] directed scan: \"%s\" NOT seen\n", WIFI_SSID);
  WiFi.scanDelete();
  return best >= 0;
}

static bool join() {
  const uint32_t t0 = millis();
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (millis() - t0 < 20000) {
    const wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) break;
    if (st == WL_CONNECT_FAILED) {
      Serial.println("[wifi] join REFUSED (wrong password?)");
      return false;
    }
    delay(50);
  }
  if (WiFi.status() != WL_CONNECTED) {
    // Associated but no address is the usual case on a network that only serves reserved addresses.
    Serial.printf("[wifi] no connection after 20 s (status %d): no address given? Some networks want a DHCP reservation for this MAC\n",
                  static_cast<int>(WiFi.status()));
    return false;
  }
  Serial.printf("[wifi] joined in %u ms, RSSI %d dBm, channel %d\n", static_cast<unsigned>(millis() - t0),
                static_cast<int>(WiFi.RSSI()), static_cast<int>(WiFi.channel()));
  Serial.printf("[wifi] address %s, gateway %s, DNS %s\n", WiFi.localIP().toString().c_str(),
                WiFi.gatewayIP().toString().c_str(), WiFi.dnsIP().toString().c_str());
  return true;
}

static void syncClock() {
  sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  configTime(0, 0, NTP_SERVER);
  const uint32_t t0 = millis();
  sntp_sync_status_t st = SNTP_SYNC_STATUS_RESET;
  while (millis() - t0 < NTP_TIMEOUT_MS) {
    st = sntp_get_sync_status();
    if (st == SNTP_SYNC_STATUS_COMPLETED) break;
    delay(20);
  }
  sntp_stop();
  if (st != SNTP_SYNC_STATUS_COMPLETED) {
    Serial.printf("[ntp] no answer from %s within %u s\n", NTP_SERVER, static_cast<unsigned>(NTP_TIMEOUT_MS / 1000));
    return;
  }
  const time_t now = time(nullptr);
  struct tm t;
  gmtime_r(&now, &t);
  Serial.printf("[ntp] clock set from %s in %u ms: %04d-%02d-%02d %02d:%02d:%02d UTC\n", NTP_SERVER,
                static_cast<unsigned>(millis() - t0), t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
                t.tm_sec);
}

static void mqtt() {
  s_mqtt.setServer(MQTT_HOST, MQTT_PORT);
  s_mqtt.setSocketTimeout(5);
  s_mqtt.setCallback(onMessage);
  const uint32_t t0 = millis();
  if (!s_mqtt.connect("e2008-telemetry-bench")) {   // anonymous, as the firmware
    Serial.printf("[mqtt] connect to %s:%d FAILED (state %d)\n", MQTT_HOST, MQTT_PORT, s_mqtt.state());
    return;
  }
  Serial.printf("[mqtt] connected to %s:%d in %u ms\n", MQTT_HOST, MQTT_PORT, static_cast<unsigned>(millis() - t0));
  s_expected = String("{\"bench\":\"wifi\",\"rssi\":") + WiFi.RSSI() + ",\"uptime_s\":" + (millis() / 1000) + "}";
  s_echoed = false;
  bool ok = s_mqtt.publish(kTopic, s_expected.c_str(), true) && s_mqtt.subscribe(kTopic);
  for (const uint32_t ts = millis(); ok && !s_echoed && millis() - ts < 3000;) {
    s_mqtt.loop();
    delay(10);
  }
  Serial.printf("[mqtt] retained publish on %s: %s\n", kTopic,
                s_echoed ? "DELIVERED (the broker sent it back)" : "NOT confirmed (ACL or broker?)");
  s_mqtt.unsubscribe(kTopic);
  s_mqtt.publish(kTopic, "", true);                // clears the retained message
  s_mqtt.disconnect();
  delay(20);
  s_tcp.stop();
}

void setup() {
  Serial.begin(115200);
  delay(3000);                                     // time to open a serial monitor after the upload
  Serial.printf("\n=== e-2008 telemetry: home Wi-Fi check, built %s %s ===\n", __DATE__, __TIME__);
  Serial.printf("[battery] %u mV\n", static_cast<unsigned>(batteryMv()));
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  Serial.printf("[wifi] station MAC %s (the one to reserve in DHCP)\n", WiFi.macAddress().c_str());
  fullScan();
  if (directedScan() && join()) {
    syncClock();
    mqtt();
  }
  Serial.println("[watch] a status line every 10 s for 5 min");
  for (const uint32_t t0 = millis(); millis() - t0 < 5UL * 60UL * 1000UL;) {
    Serial.printf("[watch] %3u s: %s, RSSI %d dBm, battery %u mV\n", static_cast<unsigned>((millis() - t0) / 1000),
                  WiFi.status() == WL_CONNECTED ? "connected" : "NOT connected", static_cast<int>(WiFi.RSSI()),
                  static_cast<unsigned>(batteryMv()));
    delay(10000);
  }
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_OFF);
  Serial.println("=== Wi-Fi check done ===");
}

void loop() { delay(1000); }
