#include "payload.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <esp_system.h>

#include "config.h"
#include "state.h"
#include "trace_store.h"

namespace {

// Minimal JSON object writer: numbers, fixed strings, booleans and null only (no escaping needed).
struct Json {
  char*  out;
  size_t cap;
  size_t len;
  bool   first;
  bool   overflow;

  void raw(const char* fmt, ...) {
    if (overflow) return;
    va_list ap;
    va_start(ap, fmt);
    const int w = vsnprintf(out + len, cap - len, fmt, ap);
    va_end(ap);
    if (w < 0 || static_cast<size_t>(w) >= cap - len) {
      overflow = true;
      return;
    }
    len += static_cast<size_t>(w);
  }
  void key(const char* k) {
    raw(first ? "\"%s\":" : ",\"%s\":", k);
    first = false;
  }
  void num(const char* k, double v, int decimals) {
    key(k);
    if (isnan(v)) raw("null");
    else raw("%.*f", decimals, v);
  }
  void integer(const char* k, int64_t v) {
    key(k);
    raw("%lld", static_cast<long long>(v));
  }
  void text(const char* k, const char* v) {
    key(k);
    raw("\"%s\"", v);
  }
  void flag(const char* k, bool v) {
    key(k);
    raw(v ? "true" : "false");
  }
  void none(const char* k) {
    key(k);
    raw("null");
  }
};

int64_t ageS(int64_t at, int64_t now) { return now > at ? now - at : 0; }

const char* resetName(uint8_t r) {
  switch (static_cast<esp_reset_reason_t>(r)) {
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_BROWNOUT: return "brownout";
    default: return "other";
  }
}

}  // namespace

size_t buildPayload(char* out, size_t cap, const PayloadIn& in) {
  if (out == nullptr || cap < 2) return 0;
  Json j{out, cap, 0, true, false};
  j.raw("{");
  j.integer("v", PAYLOAD_SCHEMA);
  j.text("fw", FW_VERSION);
  j.integer("boot", g_st.bootCount);
  j.text("bus", policy::busName(in.bus));
  if (g_st.socKnown) {
    j.num("soc", g_st.socPct, 1);
    j.integer("soc_age_s", ageS(g_st.socAt, in.now));
    j.num("hv_v", g_st.packV, 1);
  } else {
    j.none("soc");
    j.none("soc_age_s");
    j.none("hv_v");
  }
  if (g_st.cabinKnown) j.num("cabin_c", g_st.cabinC, 1);
  else j.none("cabin_c");
  j.flag("chg", in.chargeOn);
  j.integer("vbat_mv", in.vbatMv);
  if (in.chargeTestMv != kNoChargeTest) j.integer("chg_test_mv", in.chargeTestMv);
  else j.none("chg_test_mv");
  j.integer("rescues", g_st.rescueCount);
  j.text("loc", in.atHome ? "home" : "away");
  if (!in.atHome && g_st.fixKnown) {
    j.num("lat", g_st.lat, 6);
    j.num("lon", g_st.lon, 6);
    j.num("acc_m", g_st.accM, 0);
    j.num("spd_kmh", g_st.speedKmh, 0);
    j.integer("fix_age_s", ageS(g_st.fixAt, in.now));
  } else {
    j.none("lat");
    j.none("lon");
    j.none("acc_m");
    j.none("spd_kmh");
    j.none("fix_age_s");
  }
  j.text("link", in.viaWifi ? "wifi" : "lte");
  j.integer(in.viaWifi ? "rssi" : "csq", in.signal);
  if (g_st.clockSynced) j.integer("ts", in.now);
  else j.none("ts");
  j.integer("awake_ms", in.awakeMs);
  j.integer("fails", g_st.publishFailCount);
  j.integer("deadline_hits", g_st.deadlineHits);
  j.integer("brownouts", g_st.brownouts);
  j.integer("resets", g_st.abnormalResets);
  // Diagnostics: cause of the last abnormal reset, how the last LTE session ended, MQTT failures on Wi-Fi
  if (g_st.lastAbnormalReason != 0) j.text("rst", resetName(g_st.lastAbnormalReason));
  else j.none("rst");
  if (g_st.lteStage[0] != '\0') {
    j.text("lte_stage", g_st.lteStage);
    j.integer("lte_reg", g_st.lteReg);
    j.integer("lte_http", g_st.lteHttp);
  } else {
    j.none("lte_stage");
    j.none("lte_reg");
    j.none("lte_http");
  }
  j.integer("lte_fails", g_st.cellFailStreak);
  j.integer("wifi_mqtt_fails", g_st.wifiMqttFails);
  // This wake's GPS attempt: time spent, satellites used / in view, best signal, NMEA characters.
  if (in.gps != nullptr) {
    j.integer("gps_ms", in.gps->waitedMs);
    j.integer("gps_used", in.gps->sats);
    j.integer("gps_view", in.gps->view);
    j.integer("gps_snr", in.gps->snrMax);
    j.integer("gps_strong", in.gps->strong);
    j.integer("gps_chars", in.gps->chars);
  } else {
    j.none("gps_ms");
    j.none("gps_used");
    j.none("gps_view");
    j.none("gps_snr");
    j.none("gps_strong");
    j.none("gps_chars");
  }
  // Raw CAN frames of this wake, only when some were caught (car on): {"552": "0080...", ...}.
  if (in.can != nullptr && in.can->seen > 0) {
    j.key("can");
    if (!j.overflow) {
      const size_t w = canraw::writeJson(out + j.len, cap - j.len, *in.can);
      if (w == 0) j.overflow = true;
      else j.len += w;
    }
  }
  // GPS trace since the previous report: [seconds before now, lat, lon], oldest first; [] if none.
  j.key("trk");
  if (!j.overflow) {
    const size_t w = trace::writeJson(out + j.len, cap - j.len, traceStore(), in.now);
    if (w == 0) j.overflow = true;
    else j.len += w;
  }
  j.raw("}");
  return j.overflow ? 0 : j.len;
}
