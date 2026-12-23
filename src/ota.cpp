#include "ota.h"

#include <HTTPClient.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "log.h"
#include "net_cell.h"
#include "power.h"
#include "secrets_select.h"

#if OTA_LTE && !defined(OTA_LTE_URL_PREFIX)
#error "OTA_LTE needs OTA_LTE_URL_PREFIX in include/secrets.h"
#endif

// The Arduino core confirms a pending image by itself at boot unless this returns true: we confirm it in
// main.cpp, only after a successful publish.
extern "C" bool verifyRollbackLater() { return true; }

namespace ota {

bool pendingVerify() {
  esp_ota_img_states_t st;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
         st == ESP_OTA_IMG_PENDING_VERIFY;
}

bool markValid() {
  const esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
  LOGF("OTA: version %s %s", FW_VERSION, e == ESP_OK ? "confirmed" : "NOT confirmed (error)");
  return e == ESP_OK;
}

// --- minimal reading of our own flat manifest
static int valueStart(const String& j, const char* key) {
  const String k = String('"') + key + '"';
  int p = j.indexOf(k);
  if (p < 0) return -1;
  p = j.indexOf(':', p + k.length());
  if (p < 0) return -1;
  for (++p; p < static_cast<int>(j.length()) && isspace(static_cast<unsigned char>(j[p])); ++p) {}
  return p;
}

static bool jsonString(const String& j, const char* key, String& out) {
  const int p = valueStart(j, key);
  if (p < 0 || j[p] != '"') return false;
  const int q = j.indexOf('"', p + 1);
  if (q < 0) return false;
  out = j.substring(p + 1, q);
  return true;
}

static bool jsonUint(const String& j, const char* key, uint32_t& out) {
  const int p = valueStart(j, key);
  if (p < 0 || !isdigit(static_cast<unsigned char>(j[p]))) return false;
  out = static_cast<uint32_t>(strtoul(j.c_str() + p, nullptr, 10));
  return true;
}

static bool parseVersion(const char* s, int v[3]) {
  char tail = 0;
  return sscanf(s, "%d.%d.%d%c", &v[0], &v[1], &v[2], &tail) == 3;
}

static int compareVersions(const int a[3], const int b[3]) {
  for (int i = 0; i < 3; ++i) {
    if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
  }
  return 0;
}

// --- writing the other app slot, hashing on the way
class SlotWriter {
 public:
  bool begin(uint32_t size) {
    if (!Update.begin(size, U_FLASH)) {
      LOGF("OTA: cannot start (%s)", Update.errorString());
      return false;
    }
    mbedtls_sha256_init(&sha_);
    mbedtls_sha256_starts_ret(&sha_, 0);
    open_ = true;
    return true;
  }
  bool write(const uint8_t* p, size_t n) {
    mbedtls_sha256_update_ret(&sha_, p, n);
    got_ += n;
    return Update.write(const_cast<uint8_t*>(p), n) == n;
  }
  uint32_t got() const { return got_; }
  bool finish(uint32_t size, const String& sha256Hex) {
    uint8_t digest[32];
    mbedtls_sha256_finish_ret(&sha_, digest);
    mbedtls_sha256_free(&sha_);
    open_ = false;
    char hex[65];
    for (int i = 0; i < 32; ++i) snprintf(hex + 2 * i, 3, "%02x", digest[i]);
    if (got_ != size || !sha256Hex.equalsIgnoreCase(hex)) {
      LOGF("OTA: %s after %u of %u bytes, aborted", got_ != size ? "transfer cut" : "SHA-256 mismatch",
           static_cast<unsigned>(got_), static_cast<unsigned>(size));
      Update.abort();
      return false;
    }
    if (!Update.end(true)) {               // checks the image and makes it the next boot partition
      LOGF("OTA: image refused (%s)", Update.errorString());
      return false;
    }
    return true;
  }
  ~SlotWriter() {
    if (open_) {
      mbedtls_sha256_free(&sha_);
      Update.abort();
    }
  }

 private:
  mbedtls_sha256_context sha_;
  uint32_t got_ = 0;
  bool open_ = false;
};

static uint8_t s_buf[4096];

struct Offer {
  String version, url, sha;
  uint32_t size = 0;
};

// Reads the manifest and decides. Counts the try (in NVS) when it says go.
static bool accept(const String& m, uint16_t vbatMv, const char* prefix, Offer& o) {
  if (m.length() == 0) return false;
  if (!jsonString(m, "version", o.version) || !jsonString(m, "url", o.url) || !jsonString(m, "sha256", o.sha) ||
      !jsonUint(m, "size", o.size)) {
    LOGF("OTA: manifest unreadable, ignored");
    return false;
  }
  int cur[3], next[3];
  if (!parseVersion(FW_VERSION, cur) || !parseVersion(o.version.c_str(), next)) {
    LOGF("OTA: version \"%s\" unreadable, ignored", o.version.c_str());
    return false;
  }
  if (compareVersions(next, cur) <= 0) return false;     // same or older: nothing to do

  const esp_partition_t* slot = esp_ota_get_next_update_partition(nullptr);
  if (!o.url.startsWith(prefix) || o.sha.length() != 64 || o.size == 0 || slot == nullptr ||
      o.size > slot->size) {
    LOGF("OTA: %s refused (URL outside our server, bad SHA-256 or size)", o.version.c_str());
    return false;
  }

  // Tries per version, in NVS: the count must survive a rollback to this very image.
  Preferences nvs;
  nvs.begin("ota", false);
  uint8_t tries = nvs.getString("ver", "") == o.version ? nvs.getUChar("tries", 0) : 0;
  if (tries >= OTA_MAX_TRIES) {
    LOGF("OTA: %s skipped, %u tries failed", o.version.c_str(), static_cast<unsigned>(tries));
    nvs.end();
    return false;
  }
  if (vbatMv != 0 && vbatMv < OTA_MIN_BATTERY_MV) {
    LOGF("OTA: %s waits, battery %u mV", o.version.c_str(), static_cast<unsigned>(vbatMv));
    nvs.end();
    return false;
  }
  // Counted before starting: a crash during the download, or a rollback after it, is a failed try.
  nvs.putString("ver", o.version);
  nvs.putUChar("tries", ++tries);
  nvs.end();
  LOGF("OTA: %s -> %s, %u bytes, try %u", FW_VERSION, o.version.c_str(), static_cast<unsigned>(o.size),
       static_cast<unsigned>(tries));
  return true;
}

// --- home Wi-Fi: plain HTTP from the LAN server (the SHA-256 comes with the manifest)
static bool downloadWifi(const Offer& o) {
  WiFiClient tcp;
  HTTPClient http;
  http.setTimeout(OTA_HTTP_TIMEOUT_MS);
  if (!http.begin(tcp, o.url)) return false;
  const int code = http.GET();
  if (code != 200) {
    LOGF("OTA: HTTP %d", code);
    http.end();
    return false;
  }
  if (http.getSize() != static_cast<int>(o.size)) {
    LOGF("OTA: server announces %d bytes, manifest %u", http.getSize(), static_cast<unsigned>(o.size));
    http.end();
    return false;
  }
  SlotWriter w;
  if (!w.begin(o.size)) {
    http.end();
    return false;
  }
  WiFiClient* in = http.getStreamPtr();
  uint32_t lastData = millis();
  bool writeOk = true;
  while (w.got() < o.size && writeOk) {
    const size_t avail = in->available();
    if (avail == 0) {
      if (!in->connected() || millis() - lastData > OTA_HTTP_TIMEOUT_MS) break;
      delay(2);
      continue;
    }
    size_t want = avail < sizeof(s_buf) ? avail : sizeof(s_buf);
    if (want > o.size - w.got()) want = o.size - w.got();
    const int n = in->read(s_buf, want);
    if (n <= 0) continue;
    writeOk = w.write(s_buf, n);
    lastData = millis();
  }
  http.end();
  if (!writeOk) {
    LOGF("OTA: flash write error");
    return false;
  }
  return w.finish(o.size, o.sha);
}

bool applyFromWifi(const String& m, uint16_t vbatMv) {
  Offer o;
  if (!accept(m, vbatMv, OTA_URL_PREFIX, o)) return false;
  const uint32_t t0 = millis();
  if (!downloadWifi(o)) return false;
  LOGF("OTA: installed over Wi-Fi in %lu ms, restarting into %s", static_cast<unsigned long>(millis() - t0),
       o.version.c_str());
  return true;
}

#if OTA_LTE
// --- LTE: HTTPS through the modem, byte ranges of OTA_LTE_CHUNK (the modem caches each response). A piece that does
// not come whole (dead zone, change of cell, connection cut) is asked for again in the same 4G session, from the first
// byte missing: what is written stays written.
static constexpr uint32_t kLteMaxMs = (OTA_LTE_TIME_S - OTA_LTE_RESERVE_S) * 1000u;   // no new request after that

// After a failed piece: a pause, then the network, waited for as long as the download may last.
static bool linkBack(uint32_t t0) {
  for (;;) {
    const uint32_t used = millis() - t0 + OTA_RETRY_WAIT_MS;
    if (used >= kLteMaxMs) return false;
    delay(OTA_RETRY_WAIT_MS);
    if (netcell::up(kLteMaxMs - used, OTA_MODEM_BUSY_MS).up) return true;
    if (!netcell::connected()) return false;            // the modem no longer answers: the caller switches it off
  }
}

static bool downloadLte(const Offer& o, uint32_t t0) {
  SlotWriter w;
  if (!w.begin(o.size)) return false;
  uint8_t fails = 0;                                    // requests in a row without one more byte
  while (w.got() < o.size) {
    if (millis() - t0 >= kLteMaxMs) break;
    const uint32_t from = w.got();
    const uint32_t to = (o.size - from > OTA_LTE_CHUNK ? from + OTA_LTE_CHUNK : o.size) - 1;
    uint32_t len = 0;
    const int code = netcell::httpsGet(o.url.c_str(), from, to, &len);
    const bool good = (code == 206 && len == to - from + 1) ||
                      (code == 200 && from == 0 && len == o.size);    // server ignored the range
    if (!good) {
      LOGF("OTA: LTE GET bytes %u-%u answered %d (%u bytes)", static_cast<unsigned>(from),
           static_cast<unsigned>(to), code, static_cast<unsigned>(len));
    }
    for (uint32_t off = 0; good && off < len;) {
      const uint32_t n = len - off > 1024 ? 1024 : len - off;
      const int r = netcell::httpsRead(off, s_buf, n);
      if (r <= 0) {
        LOGF("OTA: LTE read failed at byte %u", static_cast<unsigned>(from + off));
        break;
      }
      if (!w.write(s_buf, static_cast<size_t>(r))) {
        LOGF("OTA: flash write error at byte %u", static_cast<unsigned>(from + off));
        netcell::httpsDone();
        return false;
      }
      off += static_cast<uint32_t>(r);
    }
    netcell::httpsDone();
    if (good && w.got() == from + len) {
      fails = 0;
      continue;
    }
    if (code >= 400 && code < 500) break;               // refused by the server: the offer is gone
    fails = w.got() > from ? 1 : fails + 1;
    if (fails >= OTA_PIECE_TRIES || !linkBack(t0)) break;
    LOGF("OTA: LTE again from byte %u of %u", static_cast<unsigned>(w.got()), static_cast<unsigned>(o.size));
  }
  return w.finish(o.size, o.sha);                       // not whole: says so, and nothing changes
}

bool applyFromLte(uint16_t vbatMv) {
  uint32_t len = 0;
  const int code = netcell::httpsGet(OTA_LTE_URL_PREFIX "manifest.json", 0, 0, &len);
  String m;
  if (code == 200 && len > 0 && len < sizeof(s_buf)) {
    const int r = netcell::httpsRead(0, s_buf, len);
    if (r > 0) {
      s_buf[r] = 0;
      m = reinterpret_cast<const char*>(s_buf);
    }
  }
  netcell::httpsDone();
  if (code != 200) {
    if (code != 404) LOGF("OTA: LTE manifest answered %d", code);
    return false;
  }
  Offer o;
  if (!accept(m, vbatMv, OTA_LTE_URL_PREFIX, o)) return false;
  power::extendDeadline(OTA_LTE_TIME_S);     // ~480 kB through the modem UART: minutes, not seconds
  const uint32_t t0 = millis();
  if (!downloadLte(o, t0)) return false;
  LOGF("OTA: installed over LTE in %lu ms, restarting into %s", static_cast<unsigned long>(millis() - t0),
       o.version.c_str());
  return true;
}
#endif

}  // namespace ota
