// Firmware update. The module sleeps, so it pulls:
// - LTE (OTA_LTE): after each webhook POST it fetches OTA_LTE_URL_PREFIX "manifest.json" (secret path on the
//   public HTTPS server, same certificate check as the webhook), image from the same prefix, downloaded through
//   the modem in byte ranges; a range cut by the network is asked for again, from the first byte missing;
// - home Wi-Fi (WIFI_ENABLED): after each MQTT publish it reads the retained manifest on MQTT_TOPIC_OTA, image
//   from OTA_URL_PREFIX (a server of the LAN).
// Manifest: {"version":"0.3.5","url":"<prefix>e2008-0.3.5.bin","size":480400,"sha256":"<hex>"}
// A newer version from the expected prefix is written to the other app slot while its SHA-256 is
// computed; any mismatch and nothing changes.
// Rollback: the new image boots "pending verify" and is confirmed only once it has published (Wi-Fi or
// LTE, main.cpp). Until then a crash makes the bootloader go back to the previous image, and so does the
// end of the cycle, turned into a restart (power::restartInsteadOfSleep: a deep-sleep wake would skip
// that check). The previous image skips that version after OTA_MAX_TRIES attempts (counted in NVS, so
// the count survives the rollback).
#pragma once
#include <Arduino.h>

namespace ota {

bool pendingVerify();   // running image not confirmed yet: first boot after an update
bool markValid();       // confirm it (cancels the rollback)

// Both return true once a new image is installed: the caller then switches its radio off and restarts.
bool applyFromWifi(const String& manifest, uint16_t vbatMv);
#if OTA_LTE
bool applyFromLte(uint16_t vbatMv);   // LTE session up, webhook POST just succeeded
#endif

}  // namespace ota
