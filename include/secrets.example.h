// The values of your own installation. Copy this file to include/secrets.h (git-ignored) and fill it in.
// Without secrets.h the firmware still builds, with these placeholders and a compiler warning.
#pragma once

// ---- Cellular
// The APN of your SIM's operator. The SIM's PIN code must be disabled.
#define CELL_APN       "internet"

// ---- Reports over 4G: a Home Assistant webhook, reached through your HTTPS reverse proxy.
// Use a long random id (openssl rand -hex 32), the same as the "e2008_webhook_id" secret of Home Assistant.
#define WEBHOOK_URL    "https://ha.example.org/api/webhook/replace-with-a-long-random-id"

// ---- Firmware update over 4G: a secret path on the same kind of HTTPS server, ending with "/" (docs/updates.md).
// The box fetches <prefix>manifest.json, then the image named in it.
#define OTA_LTE_URL_PREFIX "https://ha.example.org/e2008-ota/replace-with-a-long-random-token/"

// ---- Home point of the geofence, decimal degrees: where the car is parked at home.
// 0, 0 = none: home/away then never changes from what the module last knew.
#define HOME_LAT       0.0
#define HOME_LON       0.0

// ---- Wi-Fi path, only used when WIFI_ENABLED is 1 in config.h, and by the wifi-check bench program.
#define WIFI_SSID      "your-iot-ssid"
#define WIFI_PASSWORD  "your-wifi-password"

// MQTT broker on the LAN, without a login
#define MQTT_HOST      "192.168.0.10"
#define MQTT_PORT      1883

// A Wi-Fi network for IoT devices may have no Internet: point this at a LAN NTP server then (the router,
// for instance).
#define NTP_SERVER     "pool.ntp.org"

// Firmware update over Wi-Fi: images are fetched from under this address only, ending with "/".
#define OTA_URL_PREFIX "http://192.168.0.10:8089/e2008/"
