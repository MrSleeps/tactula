// Guition deck: Home Assistant client. See deck_ha.h.
#include "debug_log.h"
#include "p4_trace.h"
#include "deck_ha.h"
#include "deck_config.h"
#include "deck_panel.h"
#include "deck_sd.h"
#include <LittleFS.h>
#include <time.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <WebSocketsClient.h>
#include <WiFi.h>
#include <esp_task_wdt.h>
#include <algorithm>
#include <deque>
#include <new>

namespace deck {
namespace {

// The WebSocket library drops any frame over 15 KB, and the first frame of a
// subscription carries every attribute of every entity in it. A few entities
// per subscription keeps that frame small even for chatty lights.
constexpr size_t SUB_BATCH = 4;
constexpr uint32_t RECONNECT_MS = 5000;
constexpr uint32_t WEATHER_REFRESH_MS = 60000;
constexpr size_t MAX_QUEUED_CALLS = 8;

// ArduinoJson grows a document in small blocks, and small blocks land in
// internal RAM. A filtered /api/states of a real installation is hundreds of
// blocks; it emptied the internal heap and stalled the portal's sockets.
struct PsramAllocator : ArduinoJson::Allocator {
  void* allocate(size_t n) override { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }
  void deallocate(void* p) override { heap_caps_free(p); }
  void* reallocate(void* p, size_t n) override { return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM); }
};
ArduinoJson::Allocator* psram() {
  static PsramAllocator a;
  return &a;
}

SemaphoreHandle_t s_lock = nullptr;
struct Lock {
  Lock() { xSemaphoreTake(s_lock, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_lock); }
};

// --- guarded by s_lock ---
String s_url, s_token;
uint32_t s_credGen = 1;
HaLink s_link = HA_NOT_CONFIGURED;
String s_error, s_haVersion;
struct Entry {
  String id;
  HaEntity e;
};
std::vector<Entry> s_store;
std::vector<String> s_wanted;
std::vector<String> s_dashboardWanted, s_audioWanted;
uint32_t s_wantedGen = 1;
uint32_t s_version = 1;
struct Call {
  String domain, service, target, data;
  uint32_t tracking;
};
struct CallResultSlot {
  uint32_t id = 0;
  bool ready = false;
  HaCallResult result;
};
CallResultSlot s_results[16];
uint32_t s_nextTracking = 0;
std::deque<Call> s_calls;
struct Failure {
  String entity, message;
};
std::deque<Failure> s_failures;
struct RawId {
  char id[HA_RAW_ID];
};
RawId* s_raw = nullptr;  // PSRAM, sorted
size_t s_rawCount = 0;
HaRawHook s_rawHook = nullptr;

int rawCmp(const void* a, const void* b) { return strcmp((const char*)a, (const char*)b); }

// Registry lookup: queued under s_lock, then owned by the HA task.
constexpr size_t REG_BATCH = 6;  // get_entries answers stay well under the frame limit
struct RegJob {
  String tmpl;
  uint32_t tag = 0;
  HaRegDone done = nullptr;
  HaRegEntry* list = nullptr;  // PSRAM
  size_t count = 0, next = 0;
  uint32_t waitId = 0;
  bool started = false;
};
RegJob* s_regQueued = nullptr;

// --- HA task only ---
RegJob* s_reg = nullptr;
WebSocketsClient s_ws;
bool s_started = false;
uint32_t s_appliedCredGen = 0;
uint32_t s_subscribedGen = 0;
uint32_t s_nextId = 1;
uint32_t s_lastWeatherRefresh = 0;
std::vector<uint32_t> s_subIds;
std::vector<uint32_t> s_mediaRegistryIds;
struct Pending {
  uint32_t id;
  String entity;
  uint32_t tracking;
};
std::vector<Pending> s_pending;
bool s_everConnected = false;

// --- History store and worker handle, guarded by s_lock ---
struct HistoryData {
  float value[HA_HISTORY_POINTS], weight[HA_HISTORY_POINTS];
  float low[HA_HISTORY_POINTS], high[HA_HISTORY_POINTS];
  time_t end = 0, cursor = 0;
  float live = NAN;
};
struct History {
  HaHistoryKey key;
  HistoryData data, tail;
  bool configured = false, detail = false, fetching = false;
  uint32_t id = 0, request = 0, version = 0, due = 0;
};
std::vector<History*> s_history;
uint32_t s_histVersion = 1, s_histId = 0;
TaskHandle_t s_histTask = nullptr;
void historyTask(void*);

void clearHistory(HistoryData& d, time_t end, float live) {
  for (int i = 0; i < HA_HISTORY_POINTS; i++) {
    d.value[i] = d.low[i] = d.high[i] = NAN;
    d.weight[i] = 0;
  }
  d.end = d.cursor = end;
  d.live = live;
}

void addHistory(HistoryData& d, int i, float value, float seconds) {
  if (!isfinite(value) || seconds <= 0) return;
  const float total = d.weight[i] + seconds;
  d.value[i] = d.weight[i] > 0 ? (float)(((double)d.value[i] * d.weight[i] +
                                       (double)value * seconds) / total) : value;
  d.weight[i] = total;
  d.low[i] = isnan(d.low[i]) ? value : min(d.low[i], value);
  d.high[i] = isnan(d.high[i]) ? value : max(d.high[i], value);
}

void shiftHistory(HistoryData& d, time_t end, int width) {
  const int n = (int)min((time_t)HA_HISTORY_POINTS, (end - d.end) / width);
  if (n <= 0) return;
  for (int i = 0; i < HA_HISTORY_POINTS; i++) {
    d.value[i] = i + n < HA_HISTORY_POINTS ? d.value[i + n] : NAN;
    d.weight[i] = i + n < HA_HISTORY_POINTS ? d.weight[i + n] : 0;
    d.low[i] = i + n < HA_HISTORY_POINTS ? d.low[i + n] : NAN;
    d.high[i] = i + n < HA_HISTORY_POINTS ? d.high[i + n] : NAN;
  }
  d.end = end;
}

bool advanceHistory(HistoryData& d, uint8_t hours, time_t now) {
  if (!d.end || now <= d.cursor) return false;
  const int width = hours * 3600 / HA_HISTORY_POINTS;
  const time_t end = now > d.end ? d.end + ((now - d.end + width - 1) / width) * width : d.end;
  const bool shifted = end != d.end;
  shiftHistory(d, end, width);
  const time_t start = d.end - hours * 3600;
  time_t at = max(d.cursor, start);
  bool changed = shifted;
  while (at < now) {
    const int i = min(HA_HISTORY_POINTS - 1, (int)((at - start) / width));
    const time_t to = min(now, start + (i + 1) * width);
    const float before = d.value[i], low = d.low[i], high = d.high[i];
    addHistory(d, i, d.live, (float)(to - at));
    changed = changed || (isfinite(before) != isfinite(d.value[i])) ||
              (isfinite(before) && (before != d.value[i] || low != d.low[i] || high != d.high[i]));
    at = to;
  }
  d.cursor = now;
  return changed;
}

// Called with s_lock held; integrate the old state before accepting the new one.
void historyLive(time_t now) {
  if (now < 1609459200) return;
  for (History* h : s_history) {
    bool changed = advanceHistory(h->data, h->key.hours, now);
    float value = NAN;
    if (s_link == HA_CONNECTED)
      for (const Entry& en : s_store)
        if (en.id == h->key.entity && en.e.known) { haNumericState(en.e.state, value); break; }
    if (!h->data.end) clearHistory(h->data, now, value);
    h->data.live = value;
    if (h->fetching) {
      advanceHistory(h->tail, h->key.hours, now);
      h->tail.live = value;
    }
    if (changed) h->version = ++s_histVersion;
  }
}

History* findHistory(const String& entity, uint8_t hours) {
  for (History* h : s_history)
    if (h->key.entity == entity && h->key.hours == hours) return h;
  return nullptr;
}

History* ensureHistory(const String& entity, uint8_t hours) {
  if (!entity.length()) return nullptr;
  if (History* h = findHistory(entity, hours)) return h;
  void* mem = heap_caps_malloc(sizeof(History), MALLOC_CAP_SPIRAM);
  if (!mem) return nullptr;
  History* h = new (mem) History;
  h->key.entity = entity;
  h->key.hours = hours;
  h->id = ++s_histId;
  clearHistory(h->data, 0, NAN);
  clearHistory(h->tail, 0, NAN);
  s_history.push_back(h);
  return h;
}

void pruneHistory() {
  for (auto it = s_history.begin(); it != s_history.end();) {
    History* h = *it;
    if (h->configured || h->detail) { ++it; continue; }
    h->~History();
    heap_caps_free(h);
    it = s_history.erase(it);
  }
}

void startHistoryTask() {
  if (!s_histTask && !s_history.empty())
    // Stack in PSRAM: this task never touches flash (NVS, LittleFS).
    xTaskCreatePinnedToCoreWithCaps(historyTask, "deck_hist", 6144, nullptr, 2, &s_histTask, 0, MALLOC_CAP_SPIRAM);
}

void setLink(HaLink l, const String& err = String()) {
  Lock g;
  if (s_link != l || (err.length() && err != s_error)) s_version++;
  const bool connected = l == HA_CONNECTED && s_link != l;
  historyLive(time(nullptr));
  s_link = l;
  if (connected) for (History* h : s_history) { h->due = 0; h->request++; }
  if (l != HA_CONNECTED)
    for (History* h : s_history) h->data.live = h->tail.live = NAN;
  if (err.length()) s_error = err;
  if (l == HA_CONNECTED) s_error = "";
}

void loadCredentials() {
  Preferences p;
  if (p.begin("deckha", true)) {
    s_url = p.getString("url", "");
    s_token = p.getString("token", "");
    p.end();
  }
}

// "http://host:port" (or "host:port", "host") -> host, port.
bool parseUrl(const String& url, String& host, uint16_t& port, String& err) {
  String u = url;
  u.trim();
  while (u.endsWith("/")) u.remove(u.length() - 1);
  if (u.startsWith("https://")) {
    err = "https is not supported yet - use the LAN http address";
    return false;
  }
  if (u.startsWith("http://")) u = u.substring(7);
  const int slash = u.indexOf('/');
  if (slash >= 0) u = u.substring(0, slash);
  const int colon = u.indexOf(':');
  if (colon >= 0) {
    host = u.substring(0, colon);
    port = (uint16_t)u.substring(colon + 1).toInt();
  } else {
    host = u;
    port = 8123;
  }
  if (!host.length() || port == 0) {
    err = "invalid Home Assistant address";
    return false;
  }
  return true;
}

bool sendJson(JsonDocument& doc) {
  String out;
  serializeJson(doc, out);
  return s_ws.sendTXT(out);
}

// The climate attribute a number field holds, or null for other keys.
float* climateField(HaEntity& e, const char* k) {
  if (!strcmp(k, "temperature")) return &e.target;
  if (!strcmp(k, "target_temp_low")) return &e.targetLow;
  if (!strcmp(k, "target_temp_high")) return &e.targetHigh;
  if (!strcmp(k, "current_temperature")) return &e.current;
  if (!strcmp(k, "min_temp")) return &e.tempMin;
  if (!strcmp(k, "max_temp")) return &e.tempMax;
  if (!strcmp(k, "target_temp_step")) return &e.tempStep;
  return nullptr;
}

void clearClimate(HaEntity& e) {
  e.target = e.targetLow = e.targetHigh = e.current = NAN;
  e.tempMin = e.tempMax = e.tempStep = NAN;
  e.hvacAction = "";
  e.hvacModes = "";
}

float* weatherField(HaEntity& e, const char* k) {
  if (!strcmp(k, "temperature")) return &e.weatherTemp;
  if (!strcmp(k, "apparent_temperature")) return &e.weatherFeels;
  if (!strcmp(k, "humidity")) return &e.weatherHumidity;
  if (!strcmp(k, "wind_speed")) return &e.weatherWind;
  if (!strcmp(k, "wind_gust_speed")) return &e.weatherGust;
  if (!strcmp(k, "pressure")) return &e.weatherPressure;
  if (!strcmp(k, "visibility")) return &e.weatherVisibility;
  if (!strcmp(k, "uv_index")) return &e.weatherUV;
  if (!strcmp(k, "dew_point")) return &e.weatherDew;
  if (!strcmp(k, "precipitation_probability")) return &e.weatherRainChance;
  if (!strcmp(k, "wind_bearing")) return &e.weatherBearing;
  return nullptr;
}

String* weatherUnitField(HaEntity& e, const char* k) {
  if (!strcmp(k, "temperature_unit")) return &e.weatherTempUnit;
  if (!strcmp(k, "wind_speed_unit")) return &e.weatherWindUnit;
  if (!strcmp(k, "pressure_unit")) return &e.weatherPressureUnit;
  if (!strcmp(k, "visibility_unit")) return &e.weatherVisibilityUnit;
  return nullptr;
}

void clearWeather(HaEntity& e) {
  e.weatherTemp = e.weatherFeels = e.weatherHumidity = NAN;
  e.weatherWind = e.weatherGust = e.weatherPressure = NAN;
  e.weatherVisibility = e.weatherUV = e.weatherDew = NAN;
  e.weatherRainChance = e.weatherBearing = NAN;
  e.weatherTempUnit = e.weatherWindUnit = e.weatherPressureUnit = e.weatherVisibilityUnit = "";
}

bool historyEpoch(const char* s, time_t& epoch);

void entityFromAttrs(HaEntity& e, JsonObjectConst a, bool isWeather) {
  if (a.isNull()) return;
  if (a["friendly_name"].is<const char*>()) e.name = (const char*)a["friendly_name"];
  if (a["icon"].is<const char*>()) e.icon = (const char*)a["icon"];
  if (a["unit_of_measurement"].is<const char*>()) e.unit = (const char*)a["unit_of_measurement"];
  if (a["device_class"].is<const char*>()) e.deviceClass = (const char*)a["device_class"];
  // Present-but-null (a light turning off) must clear it, so look at the
  // keys rather than at a["brightness"], which cannot tell null from absent.
  for (JsonPairConst kv : a) {
    const char* k = kv.key().c_str();
    if (!strcmp(k, "brightness")) {
      e.brightness = kv.value().is<int>() ? kv.value().as<int>() : -1;
    } else if (!strcmp(k, "rgb_color")) {
      JsonArrayConst c = kv.value().as<JsonArrayConst>();
      e.rgb = c.size() == 3 ? (int32_t)((c[0].as<int>() & 255) << 16 | (c[1].as<int>() & 255) << 8 | (c[2].as<int>() & 255)) : -1;
    } else if (!strcmp(k, "supported_color_modes")) {
      e.lightSupportsColor = false;
      e.lightSupportsWarmth = false;
      for (JsonVariantConst mode : kv.value().as<JsonArrayConst>()) {
        const char* name = mode | "";
        if (!strcmp(name, "color_temp")) e.lightSupportsWarmth = true;
        if (!strcmp(name, "hs") || !strcmp(name, "xy") || !strcmp(name, "rgb") ||
            !strcmp(name, "rgbw") || !strcmp(name, "rgbww"))
          e.lightSupportsColor = true;
      }
    } else if (!strcmp(k, "color_temp_kelvin")) {
      e.colorTempKelvin = kv.value().is<int>() ? kv.value().as<int>() : -1;
    } else if (!strcmp(k, "min_color_temp_kelvin")) {
      e.minColorTempKelvin = kv.value().is<int>() ? kv.value().as<int>() : -1;
    } else if (!strcmp(k, "max_color_temp_kelvin")) {
      e.maxColorTempKelvin = kv.value().is<int>() ? kv.value().as<int>() : -1;
    } else if (!strcmp(k, "current_position") || !strcmp(k, "percentage")) {
      e.level = kv.value().is<float>() ? (int)lroundf(kv.value().as<float>()) : -1;
    } else if (!strcmp(k, "volume_level")) {
      e.level = kv.value().is<float>() ? (int)lroundf(kv.value().as<float>() * 100) : -1;
    } else if (!strcmp(k, "media_title")) {
      e.mediaTitle = kv.value().is<const char*>() ? (const char*)kv.value() : "";
    } else if (!strcmp(k, "media_artist")) {
      e.mediaArtist = kv.value().is<const char*>() ? (const char*)kv.value() : "";
    } else if (!strcmp(k, "is_volume_muted")) {
      e.mediaMute = kv.value().is<bool>() ? (int8_t)kv.value().as<bool>() : -1;
    } else if (!strcmp(k, "shuffle")) {
      e.mediaShuffle = kv.value().is<bool>() ? (int8_t)kv.value().as<bool>() : -1;
    } else if (!strcmp(k, "repeat")) {
      e.mediaRepeat = kv.value().is<const char*>() ? (const char*)kv.value() : "";
    } else if (!strcmp(k, "entity_picture")) {
      const char* picture = kv.value().as<const char*>();
      e.mediaPicture = picture && strlen(picture) <= 1024 ? picture : "";
    } else if (!strcmp(k, "media_album_name")) {
      e.mediaAlbum = kv.value().is<const char*>() ? (const char*)kv.value() : "";
    } else if (!strcmp(k, "source_list")) {
      e.mediaSources = "";
      for (JsonVariantConst source : kv.value().as<JsonArrayConst>()) {
        const char* name = source.as<const char*>();
        if (!name || !*name || strchr(name, '\n')) continue;
        if (e.mediaSources.length() + strlen(name) + 1 > 768) break;
        if (e.mediaSources.length()) e.mediaSources += '\n';
        e.mediaSources += name;
      }
    } else if (!strcmp(k, "app_name")) {
      e.mediaApp = kv.value().is<const char*>() ? (const char*)kv.value() : "";
    } else if (!strcmp(k, "source")) {
      e.mediaSource = kv.value().is<const char*>() ? (const char*)kv.value() : "";
    } else if (!strcmp(k, "supported_features")) {
      e.mediaFeatures = kv.value() | -1;
    } else if (!strcmp(k, "media_position")) {
      e.mediaPosition = kv.value().is<float>() ? kv.value().as<float>() : NAN;
      e.mediaPositionAt = millis();
    } else if (!strcmp(k, "media_duration")) {
      e.mediaDuration = kv.value().is<float>() ? kv.value().as<float>() : NAN;
    } else if (float* f = isWeather ? weatherField(e, k) : nullptr) {
      // Weather and climate both use "temperature", but mean different things.
      // Some providers publish integer humidity/UV/wind observations.
      const JsonVariantConst v = kv.value();
      *f = (v.is<float>() || v.is<int>() || v.is<unsigned>()) ? v.as<float>() : NAN;
    } else if (float* f = climateField(e, k)) {
      *f = kv.value().is<float>() ? kv.value().as<float>() : NAN;  // null when off
    } else if (String* u = weatherUnitField(e, k)) {
      *u = kv.value().is<const char*>() ? (const char*)kv.value() : "";
    } else if (!strcmp(k, "hvac_action")) {
      e.hvacAction = kv.value().is<const char*>() ? (const char*)kv.value() : "";
    } else if (!strcmp(k, "hvac_modes")) {
      e.hvacModes = "";
      for (JsonVariantConst m : kv.value().as<JsonArrayConst>()) {
        if (!m.is<const char*>()) continue;
        if (e.hvacModes.length()) e.hvacModes += ',';
        e.hvacModes += (const char*)m;
      }
    }
  }
  if (a["min"].is<float>()) e.numMin = a["min"].as<float>();
  if (a["max"].is<float>()) e.numMax = a["max"].as<float>();
  if (a["step"].is<float>()) e.numStep = a["step"].as<float>();
  // HA can update the timestamp without changing the numeric position (e.g.
  // successive tracks starting at zero). Re-anchor using the actual sample age.
  if (a["media_position_updated_at"].is<const char*>() && isfinite(e.mediaPosition)) {
    time_t stamp = 0;
    const time_t now = time(nullptr);
    if (now >= 1609459200 && historyEpoch(a["media_position_updated_at"].as<const char*>(), stamp)) {
      const int64_t age = std::max<int64_t>(0, (int64_t)now - stamp);
      // Limit to a plausible sample age and keep wrap-safe monotonic arithmetic.
      e.mediaPositionAt = millis() - (uint32_t)(std::min<int64_t>(age, 86400) * 1000);
      if (!e.mediaPositionAt) e.mediaPositionAt = 1;
    } else {
      e.mediaPositionAt = millis();
    }
  }

}

Entry* findEntry(const char* id) {
  for (Entry& en : s_store)
    if (en.id == id) return &en;
  return nullptr;
}

HaRawHook rawHook(const char* id) {
  Lock g;
  if (!s_rawHook || !s_rawCount || !bsearch(id, s_raw, s_rawCount, sizeof(RawId), rawCmp)) return nullptr;
  return s_rawHook;
}

// subscribe_entities event: "a" = full states, "c" = diffs, "r" = removed.
void applyEvent(JsonObjectConst ev) {
  for (JsonPairConst kv : ev["a"].as<JsonObjectConst>())
    if (HaRawHook h = rawHook(kv.key().c_str())) h(kv.key().c_str(), kv.value().as<JsonObjectConst>(), true);
  for (JsonPairConst kv : ev["c"].as<JsonObjectConst>())
    if (HaRawHook h = rawHook(kv.key().c_str())) h(kv.key().c_str(), kv.value().as<JsonObjectConst>(), false);
  for (JsonVariantConst r : ev["r"].as<JsonArrayConst>())
    if (HaRawHook h = rawHook(r | "")) h(r | "", JsonObjectConst(), true);
  Lock g;
  bool changed = false;
  for (JsonPairConst kv : ev["a"].as<JsonObjectConst>()) {
    Entry* en = findEntry(kv.key().c_str());
    if (!en) continue;
    HaEntity& e = en->e;
    e.known = true;
    e.state = (const char*)(kv.value()["s"] | "");
    e.name = "";
    e.icon = "";
    e.unit = "";
    e.deviceClass = "";
    e.brightness = -1;
    e.rgb = -1;
    e.lightSupportsColor = false;
    e.lightSupportsWarmth = false;
    e.colorTempKelvin = e.minColorTempKelvin = e.maxColorTempKelvin = -1;
    e.level = -1;
    e.mediaTitle = e.mediaArtist = "";
    e.mediaApp = e.mediaSource = e.mediaAlbum = e.mediaSources = "";
    e.mediaPositionAt = 0;
    e.mediaPicture = e.mediaRepeat = "";
    e.mediaMute = e.mediaShuffle = -1;
    e.mediaFeatures = -1;
    e.mediaPosition = e.mediaDuration = NAN;
    e.numMin = e.numMax = e.numStep = NAN;
    clearClimate(e);
    clearWeather(e);
    entityFromAttrs(e, kv.value()["a"].as<JsonObjectConst>(),
                    !strncmp(kv.key().c_str(), "weather.", 8));
    e.version++;
    changed = true;
  }
  for (JsonPairConst kv : ev["c"].as<JsonObjectConst>()) {
    Entry* en = findEntry(kv.key().c_str());
    if (!en) continue;
    HaEntity& e = en->e;
    const bool media = !strncmp(kv.key().c_str(), "media_player.", 13);
    const String previousState = media ? e.state : String();
    const String previousTitle = media ? e.mediaTitle : String();
    const String previousArtist = media ? e.mediaArtist : String();
    const String previousAlbum = media ? e.mediaAlbum : String();
    const String previousSource = media ? e.mediaSource : String();
    float previousPosition = e.mediaPosition;
    if (media && previousState == "playing" && isfinite(previousPosition) && e.mediaPositionAt) {
      previousPosition += (uint32_t)(millis() - e.mediaPositionAt) / 1000.0f;
      if (isfinite(e.mediaDuration) && e.mediaDuration > 0)
        previousPosition = std::min(previousPosition, e.mediaDuration);
    }
    JsonObjectConst plus = kv.value()["+"];
    if (!plus.isNull()) {
      if (plus["s"].is<const char*>()) e.state = (const char*)plus["s"];
      entityFromAttrs(e, plus["a"].as<JsonObjectConst>(),
                      !strncmp(kv.key().c_str(), "weather.", 8));
    }
    for (JsonVariantConst k : kv.value()["-"]["a"].as<JsonArrayConst>()) {
      const char* key = k | "";
      if (!strcmp(key, "brightness")) e.brightness = -1;
      else if (!strcmp(key, "rgb_color")) e.rgb = -1;
      else if (!strcmp(key, "supported_color_modes")) e.lightSupportsColor = e.lightSupportsWarmth = false;
      else if (!strcmp(key, "color_temp_kelvin")) e.colorTempKelvin = -1;
      else if (!strcmp(key, "min_color_temp_kelvin")) e.minColorTempKelvin = -1;
      else if (!strcmp(key, "max_color_temp_kelvin")) e.maxColorTempKelvin = -1;
      else if (!strcmp(key, "current_position") || !strcmp(key, "percentage") ||
               !strcmp(key, "volume_level"))
        e.level = -1;
      else if (!strncmp(kv.key().c_str(), "weather.", 8) && weatherField(e, key))
        *weatherField(e, key) = NAN;
      else if (float* f = climateField(e, key)) *f = NAN;
      else if (String* u = weatherUnitField(e, key)) *u = "";
      else if (!strcmp(key, "hvac_action")) e.hvacAction = "";
      else if (!strcmp(key, "hvac_modes")) e.hvacModes = "";
      else if (!strcmp(key, "media_title")) e.mediaTitle = "";
      else if (!strcmp(key, "media_artist")) e.mediaArtist = "";
      else if (!strcmp(key, "is_volume_muted")) e.mediaMute = -1;
      else if (!strcmp(key, "shuffle")) e.mediaShuffle = -1;
      else if (!strcmp(key, "repeat")) e.mediaRepeat = "";
      else if (!strcmp(key, "entity_picture")) e.mediaPicture = "";
      else if (!strcmp(key, "media_album_name")) e.mediaAlbum = "";
      else if (!strcmp(key, "source_list")) e.mediaSources = "";
      else if (!strcmp(key, "app_name")) e.mediaApp = "";
      else if (!strcmp(key, "source")) e.mediaSource = "";
      else if (!strcmp(key, "supported_features")) e.mediaFeatures = -1;
      else if (!strcmp(key, "media_position")) e.mediaPosition = NAN;
      else if (!strcmp(key, "media_duration")) e.mediaDuration = NAN;
      else if (!strcmp(key, "icon")) e.icon = "";
      else if (!strcmp(key, "unit_of_measurement")) e.unit = "";
      else if (!strcmp(key, "device_class")) e.deviceClass = "";
      else if (!strcmp(key, "friendly_name")) e.name = "";
    }
    // A state/timestamp-only pause or resume must not re-anchor an old
    // numeric sample (often zero). Preserve the elapsed position for the
    // same track; an explicit numeric sample or track change remains authoritative.
    const bool pauseResume = (previousState == "playing" && e.state == "paused") ||
                             (previousState == "paused" && e.state == "playing");
    JsonObjectConst attrs = plus["a"];
    bool positionSupplied = false;
    if (media && pauseResume) {
      for (JsonPairConst attr : attrs)
        if (!strcmp(attr.key().c_str(), "media_position")) positionSupplied = true;
    }
    bool positionRemoved = false;
    if (media && pauseResume) {
      for (JsonVariantConst k : kv.value()["-"]["a"].as<JsonArrayConst>())
        if (!strcmp(k | "", "media_position")) positionRemoved = true;
    }
    if (media && pauseResume && !positionSupplied && !positionRemoved &&
        isfinite(previousPosition) && e.mediaTitle == previousTitle &&
        e.mediaArtist == previousArtist && e.mediaAlbum == previousAlbum &&
        e.mediaSource == previousSource) {
      e.mediaPosition = previousPosition;
      e.mediaPositionAt = millis();
      if (!e.mediaPositionAt) e.mediaPositionAt = 1;
    }
    e.version++;
    changed = true;
  }
  for (JsonVariantConst r : ev["r"].as<JsonArrayConst>()) {
    Entry* en = findEntry(r | "");
    if (!en) continue;
    en->e.known = false;
    en->e.version++;
    changed = true;
  }
  if (changed) { s_version++; historyLive(time(nullptr)); }
}

// Called with s_lock held. Keep the state version and time at the actual result.
void finishCall(uint32_t tracking, const String& entity, bool ok) {
  if (!tracking) return;
  for (CallResultSlot& slot : s_results) {
    if (slot.id != tracking) continue;
    const Entry* en = findEntry(entity.c_str());
    slot.result = {ok, millis(), en ? en->e.version : 0};
    slot.ready = true;
    return;
  }
}

void failPending(const String& message) {
  Lock g;
  for (const Pending& p : s_pending) {
    finishCall(p.tracking, p.entity, false);
    s_failures.push_back({p.entity, message});
  }
  s_pending.clear();
  for (const Call& c : s_calls) {
    finishCall(c.tracking, c.target, false);
    s_failures.push_back({c.target, message});
  }
  s_calls.clear();
}

void regFinish(bool ok, const char* err);
void regReply(bool ok, JsonDocument& doc);
void regStep();

void handleText(const uint8_t* payload, size_t len) {
  JsonDocument doc(psram());
  if (deserializeJson(doc, payload, len)) return;
  const char* type = doc["type"] | "";
  if (!strcmp(type, "auth_required")) {
    String token;
    {
      Lock g;
      token = s_token;
    }
    JsonDocument a(psram());
    a["type"] = "auth";
    a["access_token"] = token;
    sendJson(a);
    setLink(HA_AUTHENTICATING);
  } else if (!strcmp(type, "auth_ok")) {
    {
      Lock g;
      s_haVersion = (const char*)(doc["ha_version"] | "");
    }
    s_everConnected = true;
    s_subscribedGen = 0;  // subscribe from scratch on every connection
    s_subIds.clear();
    setLink(HA_CONNECTED);
    debugSerial.printf("HA: connected, Home Assistant %s\n", (const char*)(doc["ha_version"] | "?"));
  } else if (!strcmp(type, "auth_invalid")) {
    setLink(HA_AUTH_FAILED, String("token rejected: ") + (const char*)(doc["message"] | ""));
    debugSerial.println("HA: authentication failed, waiting for new settings");
    s_ws.disconnect();
  } else if (!strcmp(type, "event")) {
    applyEvent(doc["event"].as<JsonObjectConst>());
  } else if (!strcmp(type, "result")) {
    const uint32_t id = doc["id"] | 0;
    const bool ok = doc["success"] | false;
    if (s_reg && s_reg->waitId == id) {
      regReply(ok, doc);
      return;
    }
    auto mediaRequest = std::find(s_mediaRegistryIds.begin(), s_mediaRegistryIds.end(), id);
    if (mediaRequest != s_mediaRegistryIds.end()) {
      s_mediaRegistryIds.erase(mediaRequest);
      if (ok) {
        Lock g;
        for (JsonPairConst kv : doc["result"].as<JsonObjectConst>()) {
          Entry* en = findEntry(kv.key().c_str());
          if (!en || !kv.value()["platform"].is<const char*>()) continue;
          const int8_t platform = !strcmp(kv.value()["platform"] | "", "webostv") ? 1 : 0;
          if (en->e.mediaWebOsPlatform != platform) {
            en->e.mediaWebOsPlatform = platform;
            ++en->e.version;
            ++s_version;
          }
        }
      }
      return;
    }
    for (size_t i = 0; i < s_pending.size(); i++) {
      if (s_pending[i].id != id) continue;
      {
        Lock g;
        finishCall(s_pending[i].tracking, s_pending[i].entity, ok);
        if (!ok)
          s_failures.push_back({s_pending[i].entity, (const char*)(doc["error"]["message"] | "service call failed")});
      }
      s_pending.erase(s_pending.begin() + i);
      return;
    }
    if (!ok) debugSerial.printf("HA: request %u failed: %s\n", (unsigned)id,
                           (const char*)(doc["error"]["message"] | "?"));
  }
}

void onWsEvent(WStype_t type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      setLink(HA_AUTHENTICATING);
      break;
    case WStype_DISCONNECTED: {
      HaLink l;
      {
        Lock g;
        l = s_link;
      }
      if (l != HA_AUTH_FAILED) setLink(s_everConnected ? HA_CONNECTING : HA_UNREACHABLE,
                                       s_everConnected ? String() : String("no answer from Home Assistant"));
      s_subscribedGen = 0;
      s_subIds.clear();
      s_mediaRegistryIds.clear();
      if (s_reg) regFinish(false, "connection to Home Assistant lost");
      // Never replay an uncertain call after a reconnect: report it instead.
      failPending("connection to Home Assistant lost");
      break;
    }
    case WStype_TEXT:
      handleText(payload, length);
      break;
    default:
      break;
  }
}

uint32_t subscribeEntities(const char* const* ids, size_t count) {
  JsonDocument d(psram());
  const uint32_t id = s_nextId++;
  d["id"] = id;
  d["type"] = "subscribe_entities";
  JsonArray batch = d["entity_ids"].to<JsonArray>();
  for (size_t i = 0; i < count; ++i) batch.add(ids[i]);
  // A missing entity_ids filter subscribes to every entity on the server.
  if (d.overflowed() || batch.size() != count || !count) return 0;
  return sendJson(d) ? id : 0;
}

bool unsubscribeEntities(uint32_t subscription) {
  JsonDocument d(psram());
  d["id"] = s_nextId++;
  d["type"] = "unsubscribe_events";
  d["subscription"] = subscription;
  return !d.overflowed() && sendJson(d);
}

void refreshWeather(uint32_t now) {
  if (now - s_lastWeatherRefresh < WEATHER_REFRESH_MS) return;
  s_lastWeatherRefresh = now;
  std::vector<String> weather;
  {
    Lock g;
    for (const auto& id : s_wanted)
      if (id.startsWith("weather.")) weather.push_back(id);
  }
  // Each subscription returns its initial state before HA processes the
  // following unsubscribe. Keep the normal live subscriptions in place.
  for (const auto& entity : weather) {
    const char* id = entity.c_str();
    const uint32_t sub = subscribeEntities(&id, 1);
    if (!sub || !unsubscribeEntities(sub)) {
      debugSerial.printf("HA: weather refresh could not be sent for %s\n", id);
      if (sub) s_ws.disconnect();  // Also releases the temporary subscription.
      return;
    }
  }
}

void resubscribe() {
  std::vector<String> wanted;
  RawId* raw = nullptr;
  size_t rawCount = 0;
  uint32_t gen;
  {
    Lock g;
    wanted = s_wanted;
    raw = s_rawCount ? (RawId*)heap_caps_malloc(s_rawCount * sizeof(RawId), MALLOC_CAP_SPIRAM) : nullptr;
    if (raw) {
      memcpy(raw, s_raw, s_rawCount * sizeof(RawId));
      rawCount = s_rawCount;
    }
    gen = s_wantedGen;
  }
  std::vector<const char*> ids;
  ids.reserve(wanted.size() + rawCount);
  for (const String& id : wanted) ids.push_back(id.c_str());
  for (size_t i = 0; i < rawCount; i++)
    if (!std::binary_search(wanted.begin(), wanted.end(), String(raw[i].id))) ids.push_back(raw[i].id);
  for (uint32_t sub : s_subIds) unsubscribeEntities(sub);
  s_subIds.clear();
  for (size_t i = 0; i < ids.size(); i += SUB_BATCH) {
    const uint32_t sub = subscribeEntities(ids.data() + i, std::min(SUB_BATCH, ids.size() - i));
    if (sub) s_subIds.push_back(sub);
  }
  heap_caps_free(raw);
  // Identify integrations for watched media entities only, in small batches.
  // Registry access may be denied: normal media controls remain available.
  std::vector<String> mediaIds;
  for (const String& id : wanted) if (id.startsWith("media_player.")) mediaIds.push_back(id);
  for (size_t i=0; i<mediaIds.size(); i+=REG_BATCH) {
    JsonDocument d(psram());
    const uint32_t id=s_nextId++;
    d["id"]=id;
    d["type"]="config/entity_registry/get_entries";
    JsonArray batch=d["entity_ids"].to<JsonArray>();
    for (size_t k=i;k<std::min(i+REG_BATCH,mediaIds.size());++k) batch.add(mediaIds[k]);
    s_mediaRegistryIds.push_back(id);
    sendJson(d);
  }
  s_subscribedGen = gen;
  s_lastWeatherRefresh = millis();
}

void sendQueuedCalls() {
  for (int n = 0; n < 4; n++) {
    Call c;
    {
      Lock g;
      if (s_link != HA_CONNECTED || s_calls.empty()) return;
      c = s_calls.front();
      s_calls.pop_front();
    }
    JsonDocument d(psram());
    const uint32_t id = s_nextId++;
    d["id"] = id;
    d["type"] = "call_service";
    d["domain"] = c.domain;
    d["service"] = c.service;
    if (c.target.length()) d["target"]["entity_id"] = c.target;
    if (c.data.length()) {
      JsonDocument data(psram());
      if (!deserializeJson(data, c.data)) d["service_data"] = data.as<JsonObjectConst>();
    }
    s_pending.push_back({id, c.target, c.tracking});
    sendJson(d);
  }
}

void haTask(void*) {
  for (;;) {
    uint32_t credGen;
    String url, token;
    {
      Lock g;
      credGen = s_credGen;
      url = s_url;
      token = s_token;
    }
    if (credGen != s_appliedCredGen) {
      s_appliedCredGen = credGen;
      if (s_started) s_ws.disconnect();
      s_started = false;
      s_everConnected = false;
      setLink(HA_NOT_CONFIGURED);
      failPending("connection to Home Assistant lost");
      if (s_reg) regFinish(false, "Home Assistant settings changed");
      {
        Lock g;
        s_error = "";
      }
    }
    if (!url.length() || !token.length()) {
      setLink(HA_NOT_CONFIGURED);
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    if (WiFi.status() != WL_CONNECTED) {
      if (s_started) {
        s_ws.disconnect();
        s_started = false;
      }
      setLink(HA_WAITING_WIFI);
      failPending("connection to Home Assistant lost");
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (haLink() == HA_AUTH_FAILED) {
      vTaskDelay(pdMS_TO_TICKS(250));  // until the settings change
      continue;
    }
    if (!s_started) {
      String host, err;
      uint16_t port;
      if (!parseUrl(url, host, port, err)) {
        setLink(HA_UNREACHABLE, err);
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
      s_ws.begin(host.c_str(), port, "/api/websocket", "");
      s_ws.onEvent(onWsEvent);
      s_ws.setReconnectInterval(RECONNECT_MS);
      s_ws.enableHeartbeat(25000, 10000, 2);
      s_started = true;
      setLink(HA_CONNECTING);
      debugSerial.printf("HA: connecting to %s:%u\n", host.c_str(), (unsigned)port);
    }
    s_ws.loop();
    static uint32_t lastHistory = 0;
    if (millis() - lastHistory >= 1000) {
      lastHistory = millis();
      Lock g;
      historyLive(time(nullptr));
    }
    if (haLink() == HA_CONNECTED) {
      uint32_t wantedGen;
      {
        Lock g;
        wantedGen = s_wantedGen;
      }
      if (s_subscribedGen != wantedGen) resubscribe();
      sendQueuedCalls();
      regStep();
      refreshWeather(millis());
    }
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}

}  // namespace

const char* haLinkName(HaLink s) {
  switch (s) {
    case HA_NOT_CONFIGURED: return "not set up";
    case HA_WAITING_WIFI: return "waiting for WiFi";
    case HA_CONNECTING: return "connecting";
    case HA_AUTHENTICATING: return "authenticating";
    case HA_CONNECTED: return "connected";
    case HA_AUTH_FAILED: return "token rejected";
    case HA_UNREACHABLE: return "unreachable";
  }
  return "?";
}

void haBegin() {
  if (s_lock) return;
  s_lock = xSemaphoreCreateMutex();
  loadCredentials();
  // Core 0 with the WiFi stack; the display pipeline owns core 1.
  xTaskCreatePinnedToCoreWithCaps(haTask, "deck_ha", 8192, nullptr, 4, nullptr, 0, MALLOC_CAP_SPIRAM);
}

void haSetCredentials(const String& url, const String& token) {
  String u = url;
  u.trim();
  Preferences p;
  if (p.begin("deckha", false)) {
    p.putString("url", u);
    if (token.length()) p.putString("token", token);
    p.end();
  }
  Lock g;
  s_url = u;
  if (token.length()) s_token = token;
  s_credGen++;
  s_version++;
}

void haClearCredentials() {
  Preferences p;
  if (p.begin("deckha", false)) {
    p.clear();
    p.end();
  }
  Lock g;
  s_url = "";
  s_token = "";
  s_credGen++;
  s_version++;
}

String haUrl() {
  Lock g;
  return s_url;
}

bool haHasToken() {
  Lock g;
  return s_token.length() > 0;
}

HaLink haLink() {
  Lock g;
  return s_link;
}

String haLastError() {
  Lock g;
  return s_error;
}

String haServerVersion() {
  Lock g;
  return s_haVersion;
}

static void refreshWantedEntities() {
  std::vector<String> sorted = s_dashboardWanted;
  sorted.insert(sorted.end(), s_audioWanted.begin(), s_audioWanted.end());
  std::sort(sorted.begin(), sorted.end());
  sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
  Lock g;
  if (sorted == s_wanted) return;
  s_wanted = sorted;
  std::vector<Entry> next;
  for (const String& id : sorted) {
    Entry* old = findEntry(id.c_str());
    next.push_back(old ? *old : Entry{id, HaEntity()});
  }
  s_store.swap(next);
  s_wantedGen++;
  s_version++;
}

void haSetEntities(const std::vector<String>& ids) {
  s_dashboardWanted = ids;
  refreshWantedEntities();
}
void haSetAudioEntities(const std::vector<String>& ids) {
  if (ids == s_audioWanted) return;
  s_audioWanted = ids;
  refreshWantedEntities();
}

void haSetRawEntities(const char* const* ids, size_t count, HaRawHook hook) {
  RawId* next = count ? (RawId*)heap_caps_calloc(count, sizeof(RawId), MALLOC_CAP_SPIRAM) : nullptr;
  size_t n = 0;
  if (next) {
    for (size_t i = 0; i < count; i++)
      if (strlen(ids[i]) < HA_RAW_ID) strlcpy(next[n++].id, ids[i], HA_RAW_ID);
    qsort(next, n, sizeof(RawId), rawCmp);
    size_t u = 0;
    for (size_t i = 0; i < n; i++)
      if (!u || strcmp(next[u - 1].id, next[i].id)) next[u++] = next[i];
    n = u;
  }
  Lock g;
  s_rawHook = hook;
  if (n == s_rawCount && (!n || !memcmp(next, s_raw, n * sizeof(RawId)))) {
    heap_caps_free(next);
    return;
  }
  heap_caps_free(s_raw);
  s_raw = next;
  s_rawCount = n;
  s_wantedGen++;
}

bool haRegistryLookup(const String& tmpl, uint32_t tag, HaRegDone done) {
  if (!s_lock || !done) return false;
  Lock g;
  if (s_regQueued) return false;
  s_regQueued = new RegJob;
  s_regQueued->tmpl = tmpl;
  s_regQueued->tag = tag;
  s_regQueued->done = done;
  return true;
}

bool haGetEntity(const String& id, HaEntity& out) {
  Lock g;
  Entry* en = findEntry(id.c_str());
  if (!en) return false;
  out = en->e;
  return true;
}

uint32_t haStoreVersion() {
  if (!s_lock) return 0;
  Lock g;
  return s_version;
}

static uint32_t queueService(const String& domain, const String& service, const String& target,
                             const String& dataJson, bool tracked) {
  if (!s_lock) return 0;
  Lock g;
  if (s_link != HA_CONNECTED || s_calls.size() >= MAX_QUEUED_CALLS) return 0;
  uint32_t id = 0;
  if (tracked) {
    for (CallResultSlot& slot : s_results) {
      if (slot.id) continue;
      do { id = ++s_nextTracking; } while (!id);
      slot.id = id;
      slot.ready = false;
      break;
    }
    if (!id) return 0;
  }
  s_calls.push_back({domain, service, target, dataJson, id});
  return tracked ? id : 1;
}

bool haCallService(const String& domain, const String& service, const String& target,
                   const String& dataJson) {
  return queueService(domain, service, target, dataJson, false) != 0;
}

uint32_t haCallServiceTracked(const String& domain, const String& service, const String& target,
                              const String& dataJson) {
  return queueService(domain, service, target, dataJson, true);
}

bool haTakeCallResult(uint32_t id, HaCallResult& result) {
  if (!s_lock || !id) return false;
  Lock g;
  for (CallResultSlot& slot : s_results) {
    if (slot.id != id || !slot.ready) continue;
    result = slot.result;
    slot.id = 0;
    return true;
  }
  return false;
}

void haForgetCallResult(uint32_t id) {
  if (!s_lock || !id) return;
  Lock g;
  for (CallResultSlot& slot : s_results) {
    if (slot.id != id) continue;
    slot.id = 0;
    slot.ready = false;
    return;
  }
}

bool haTakeFailure(String& entity, String& message) {
  if (!s_lock) return false;
  Lock g;
  if (s_failures.empty()) return false;
  entity = s_failures.front().entity;
  message = s_failures.front().message;
  s_failures.pop_front();
  return true;
}

// --- Entity list for the portal picker ---------------------------------------------
namespace {

const char* const LIST_PATH = "/ha_entities.json";
#if defined(BOARD_IS_JC8012P4A1C)
String s_entityListRam;
#endif
constexpr size_t MAX_BODY = 4 * 1024 * 1024;

// Fetch a bounded sorted page from Home Assistant. Rendering all entities in
// one request can exceed HA's template response limit on large installations.
// The pagination cursor is always an entity_id from HA (validated below).
constexpr size_t HA_LIST_PAGE = 100;
constexpr size_t HA_LIST_PAGE_MIN = 12;

String listPageTemplate(const String& after, size_t limit) {
  String t;
  t.reserve(350);
  t = "{% set after = '" + after + "' %}";
  t += "{% set ns = namespace(n=0) %}";
  t += "{% for s in states|sort(attribute='entity_id') %}";
  t += "{% if s.entity_id > after and ns.n < " + String((unsigned)limit) + " %}";
  t += "{{ s.entity_id }}\\x1f{{ s.name }}\\x1f{{ s.state }}\\x1f";
  t += "{{ s.attributes.icon|default('') }}\\x1f";
  t += "{{ s.attributes.unit_of_measurement|default('') }}\\x1e";
  t += "{% set ns.n = ns.n + 1 %}{% endif %}{% endfor %}";
  // Replace marker strings with actual control characters. ArduinoJson
  // serialises them safely as JSON escapes in renderTemplate().
  t.replace("\\x1f", String((char)0x1f));
  t.replace("\\x1e", String((char)0x1e));
  return t;
}

// Whole response body into a PSRAM buffer (caller frees). Parsing straight
// off the socket reads byte by byte and big answers hit the read timeout.
bool readBody(HTTPClient& http, char*& body, size_t& len, String& err) {
  const int declared = http.getSize();
  size_t cap = declared > 0 ? (size_t)declared + 1 : 256 * 1024;
  if (cap > MAX_BODY) {
    err = "the entity list is too large";
    return false;
  }
  body = (char*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
  if (!body) {
    err = "out of memory";
    return false;
  }
  len = 0;
  WiFiClient* in = http.getStreamPtr();  // nullptr if HA closed early
  uint32_t lastData = millis();
  while (in) {
    if (declared > 0 && len >= (size_t)declared) break;
    const int avail = in->available();
    if (avail > 0) {
      if (len + avail + 1 > cap) {
        size_t ncap = cap * 2;
        if (ncap > MAX_BODY) ncap = MAX_BODY;
        char* nb = ncap > cap ? (char*)heap_caps_realloc(body, ncap, MALLOC_CAP_SPIRAM) : nullptr;
        if (!nb) {
          heap_caps_free(body);
          body = nullptr;
          err = "the entity list is too large";
          return false;
        }
        body = nb;
        cap = ncap;
      }
      const int got = in->read((uint8_t*)body + len, min((size_t)avail, cap - len - 1));
      if (got > 0) {
        len += got;
        lastData = millis();
      }
    } else if (!in->connected()) {
      break;
    } else if (millis() - lastData > 5000) {
      break;  // stalled
    } else {
      vTaskDelay(1);
    }
    if (esp_task_wdt_status(nullptr) == ESP_OK) esp_task_wdt_reset();
  }
  body[len] = 0;
  if (declared > 0 && len < (size_t)declared) {
    heap_caps_free(body);
    body = nullptr;
    err = "the answer from Home Assistant was cut off";
    return false;
  }
  return true;
}

void appendJsonString(String& o, const char* s, size_t n) {
  o += '"';
  for (size_t i = 0; i < n; i++) {
    const unsigned char c = (unsigned char)s[i];
    if (c == '"' || c == '\\') {
      o += '\\';
      o += (char)c;
    } else if (c < 0x20) {
      char esc[8];
      snprintf(esc, sizeof(esc), "\\u%04x", c);
      o += esc;
    } else {
      o += (char)c;
    }
  }
  o += '"';
}

// Template answer -> [{"id","name","state","icon","unit"}, ...]
void recordsToJson(const char* body, size_t len, String& out, size_t& count) {
  out = "";
  out.reserve(len + len / 3 + 64);
  out += '[';
  count = 0;
  const char* p = body;
  const char* end = body + len;
  static const char* const kKeys[5] = {"id", "name", "state", "icon", "unit"};
  while (p < end) {
    const char* rec = p;
    while (p < end && *p != '\x1e') p++;
    const char* recEnd = p;
    if (p < end) p++;
    const char* f = rec;
    int field = 0;
    bool any = false;
    while (f < recEnd && field < 5) {
      const char* fe = f;
      while (fe < recEnd && *fe != '\x1f') fe++;
      if (field == 0) {
        while (f < fe && (*f == '\n' || *f == '\r' || *f == ' ')) f++;  // template whitespace
        if (f == fe) break;
        if (count) out += ',';
        out += '{';
        any = true;
      }
      if (field < 3 || fe > f) {  // icon and unit only when set
        if (field) out += ',';
        out += '"';
        out += kKeys[field];
        out += "\":";
        appendJsonString(out, f, fe - f);
      }
      field++;
      f = fe < recEnd ? fe + 1 : fe;
    }
    if (any) {
      out += '}';
      count++;
    }
  }
  out += ']';
}

bool openHa(HTTPClient& http, const char* path, String& token, String& err) {
  String url;
  {
    Lock g;
    url = s_url;
    token = s_token;
  }
  if (!url.length() || !token.length()) {
    err = "Home Assistant is not set up";
    return false;
  }
  String host;
  uint16_t port;
  if (!parseUrl(url, host, port, err)) return false;
  http.useHTTP10(true);  // plain body, no chunked framing
  http.setTimeout(8000);
  if (!http.begin("http://" + host + ":" + String(port) + path)) {
    err = "cannot open the connection";
    return false;
  }
  http.addHeader("Authorization", "Bearer " + token);
  return true;
}

// --- Registry lookup (HA task) ---

void regFinish(bool ok, const char* err) {
  RegJob* j = s_reg;
  s_reg = nullptr;
  j->done(j->tag, ok, j->list, ok ? j->count : 0, err);
  heap_caps_free(j->list);
  delete j;
}

// Rendered text in a PSRAM buffer (caller frees).
bool renderTemplate(const String& tmpl, char*& text, size_t& len, String& err) {
  HTTPClient http;
  String token;
  if (!openHa(http, "/api/template", token, err)) return false;
  http.addHeader("Content-Type", "application/json");
  JsonDocument req(psram());
  req["template"] = tmpl;
  String body;
  serializeJson(req, body);
  const int code = http.POST(body);
  if (code != 200) {
    err = code == 401 ? String("token rejected") : String("template answered ") + code;
    http.end();
    return false;
  }
  const bool ok = readBody(http, text, len, err);
  http.end();
  return ok;
}

bool regRender(RegJob& j, String& err) {
  char* text = nullptr;
  size_t len = 0;
  if (!renderTemplate(j.tmpl, text, len, err)) return false;
  size_t lines = 1;
  for (size_t i = 0; i < len; i++) lines += text[i] == '\n';
  j.list = (HaRegEntry*)heap_caps_calloc(lines, sizeof(HaRegEntry), MALLOC_CAP_SPIRAM);
  if (!j.list) {
    heap_caps_free(text);
    err = "out of memory";
    return false;
  }
  for (char* line = strtok(text, "\n"); line; line = strtok(nullptr, "\n")) {
    char* bar = strchr(line, '|');
    if (bar) *bar = 0;
    while (*line == ' ' || *line == '\r') line++;
    // A cut entity id would match the wrong entity: skip it.
    if (!*line || strlen(line) >= sizeof(HaRegEntry::entity)) continue;
    HaRegEntry& e = j.list[j.count++];
    strlcpy(e.entity, line, sizeof(e.entity));
    if (bar) strlcpy(e.extra, bar + 1, sizeof(e.extra));
    for (char* p = e.extra + strlen(e.extra); p > e.extra && (p[-1] == '\r' || p[-1] == ' ');) *--p = 0;
  }
  heap_caps_free(text);
  return true;
}

void regSendBatch() {
  JsonDocument d(psram());
  s_reg->waitId = s_nextId++;
  d["id"] = s_reg->waitId;
  d["type"] = "config/entity_registry/get_entries";
  JsonArray ids = d["entity_ids"].to<JsonArray>();
  for (size_t k = s_reg->next; k < s_reg->count && k < s_reg->next + REG_BATCH; k++)
    ids.add((const char*)s_reg->list[k].entity);
  sendJson(d);
}

void regReply(bool ok, JsonDocument& doc) {
  if (!ok) {
    regFinish(false, doc["error"]["message"] | "registry lookup failed");
    return;
  }
  JsonObjectConst result = doc["result"];
  const size_t end = min(s_reg->count, s_reg->next + REG_BATCH);
  for (size_t k = s_reg->next; k < end; k++) {
    HaRegEntry& e = s_reg->list[k];
    strlcpy(e.uid, result[(const char*)e.entity]["unique_id"] | "", sizeof(e.uid));
  }
  s_reg->next = end;
  if (end >= s_reg->count) regFinish(true, "");
  else regSendBatch();
}

void regStep() {
  if (!s_reg) {
    Lock g;
    s_reg = s_regQueued;
    s_regQueued = nullptr;
  }
  if (!s_reg || s_reg->started) return;
  s_reg->started = true;
  p4Trace::WorkerScope trace(p4Trace::Worker::HaRegistry);
  const uint32_t t0 = millis();
  String err;
  if (!regRender(*s_reg, err)) {
    regFinish(false, err.c_str());
    return;
  }
  debugSerial.printf("HA: registry lookup, %u entities (template %u ms)\n", (unsigned)s_reg->count,
                (unsigned)(millis() - t0));
  if (!s_reg->count) regFinish(true, "");
  else regSendBatch();
}

// ISO timestamps are UTC or carry an explicit offset; mktime would use local TZ.
bool historyEpoch(const char* s, time_t& epoch) {
  int y, m, d, hh, mm, ss, n = 0;
  if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &m, &d, &hh, &mm, &ss, &n) != 6 ||
      y < 1970 || m < 1 || m > 12 || d < 1 || d > 31 || hh < 0 || hh > 23 ||
      mm < 0 || mm > 59 || ss < 0 || ss > 59) return false;
  static const int monthDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
  if (d > monthDays[m - 1] + (m == 2 && leap ? 1 : 0)) return false;
  const char* p = s + n;
  if (*p == '.') { p++; if (!isdigit(*p)) return false; while (isdigit(*p)) p++; }
  int offset = 0;
  if (*p == 'Z' && !p[1]) { p++; }
  else if (*p == '+' || *p == '-') {
    const int sign = *p++ == '+' ? 1 : -1;
    int oh, om, used = 0;
    if (sscanf(p, "%2d:%2d%n", &oh, &om, &used) != 2 || p[used] ||
        oh < 0 || oh > 23 || om < 0 || om > 59) return false;
    offset = sign * (oh * 3600 + om * 60);
    p += used;
  } else return false;
  if (*p) return false;
  y -= m <= 2;
  const int era = y / 400, yo = y - era * 400;
  const int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const int days = era * 146097 + yo * 365 + yo / 4 - yo / 100 + doy - 719468;
  epoch = (time_t)((int64_t)days * 86400 + hh * 3600 + mm * 60 + ss - offset);
  return true;
}

String historyIso(time_t epoch) {
  struct tm utc;
  gmtime_r(&epoch, &utc);
  char text[24];
  strftime(text, sizeof(text), "%Y-%m-%dT%H:%M:%SZ", &utc);
  return String(text);
}

String historyEscape(const String& text) {
  String out;
  for (size_t i = 0; i < text.length(); i++) {
    const unsigned char c = text[i];
    if (isalnum(c) || c == '_' || c == '.' || c == '-') out += (char)c;
    else { char hex[4]; snprintf(hex, sizeof(hex), "%%%02X", c); out += hex; }
  }
  return out;
}

// A reply can run to megabytes (a power sensor over a week), so it is parsed
// one state at a time off the socket through a small buffer.
struct HistoryStream {
  WiFiClient* in;
  uint32_t deadline;
  bool timedOut = false;
  int back = -1;
  size_t pos = 0, len = 0;
  uint8_t buf[512];
  int read() {
    if (back >= 0) {
      const int c = back;
      back = -1;
      return c;
    }
    while (pos >= len) {
      if (!in) return -1;  // disconnected before response stream was available
      if ((int32_t)(millis() - deadline) >= 0) {
        timedOut = true;
        return -1;
      }
      const int avail = in->available();
      if (avail > 0) {
        const int got = in->read(buf, min((size_t)avail, sizeof(buf)));
        if (got > 0) { len = got; pos = 0; }
      } else if (!in->connected()) {
        return -1;
      } else {
        vTaskDelay(1);
      }
    }
    return buf[pos++];
  }
  size_t readBytes(char* out, size_t n) {
    size_t i = 0;
    for (int c; i < n && (c = read()) >= 0; i++) out[i] = (char)c;
    return i;
  }
  int next() {
    int c;
    do c = read();
    while (c == ' ' || c == '\n' || c == '\r' || c == '\t');
    return c;
  }
};

// slow: the reply did not arrive in time (too much history), retry much later.
bool fetchHistory(const HaHistoryKey& key, time_t now, HistoryData& out, String& err, bool& slow) {
  const time_t start = now - key.hours * 3600;
  clearHistory(out, now, NAN);
  HTTPClient http;
  String token;
  const String path = "/api/history/period/" + historyIso(start) + "?filter_entity_id=" +
                      historyEscape(key.entity) + "&end_time=" + historyIso(now) +
                      "&minimal_response&no_attributes";
  if (!openHa(http, path.c_str(), token, err)) return false;
  http.setConnectTimeout(3000);
  const int code = http.GET();
  if (code != 200) { err = "HTTP " + String(code); http.end(); return false; }
  HistoryStream s{http.getStreamPtr(), millis() + 20000};
  time_t at = start;
  float value = NAN;
  const int width = key.hours * 3600 / HA_HISTORY_POINTS;
  auto hold = [&](time_t until) {
    until = min(now, until);
    while (at < until) {
      const int i = min(HA_HISTORY_POINTS - 1, (int)((at - start) / width));
      const time_t to = min(until, start + (i + 1) * width);
      addHistory(out, i, value, (float)(to - at));
      at = to;
    }
  };
  JsonDocument filter(psram()), doc(psram());
  filter["state"] = true;
  filter["last_changed"] = true;
  // [[{...}, {...}]], or [] when the entity has no history.
  bool valid = s.next() == '[';
  int c = valid ? s.next() : -1;
  if (c != ']') {
    valid = valid && c == '[';
    c = valid ? s.next() : -1;
    time_t previous = 0;
    unsigned records = 0;
    while (valid && c != ']') {
      s.back = c;
      if (deserializeJson(doc, s, DeserializationOption::Filter(filter))) { valid = false; break; }
      time_t stamp;
      if (!historyEpoch(doc["last_changed"] | "", stamp) || (previous && stamp < previous)) {
        valid = false;
        break;
      }
      previous = stamp;
      if (++records % 128 == 0) vTaskDelay(1);
      if (stamp <= now) {
        if (stamp > start) hold(stamp);
        haNumericState(String(doc["state"] | ""), value);
      }
      c = s.next();
      if (c == ',') c = s.next();
      else if (c != ']') valid = false;
    }
  }
  http.end();
  if (!valid) {
    slow = s.timedOut;
    err = slow ? "history timed out" : "bad history reply";
    return false;
  }
  hold(now);
  return true;
}

void historyTask(void*) {
  size_t next = 0;
  for (;;) {
    HaHistoryKey key;
    uint32_t id = 0, request = 0, credentials = 0;
    const time_t now = time(nullptr);
    {
      Lock g;
      if (s_link == HA_CONNECTED && now >= 1609459200) {
        for (size_t n = 0; n < s_history.size(); n++) {
          const size_t i = (next + n) % s_history.size();
          History* h = s_history[i];
          if (h->due && (int32_t)(millis() - h->due) < 0) continue;
          next = (i + 1) % s_history.size();
          key = h->key;
          id = h->id;
          request = h->request;
          credentials = s_credGen;
          clearHistory(h->tail, now, h->data.live);
          h->fetching = true;
          break;
        }
      }
    }
    if (!id) { vTaskDelay(pdMS_TO_TICKS(250)); continue; }
    // The reply lands on core 0, where the compositor's helper builds frames.
    for (int i = 0; i < 100 && (compMode() == COMP_ANIM || compMode() == COMP_DRAG); i++)
      vTaskDelay(pdMS_TO_TICKS(20));
    HistoryData* result = (HistoryData*)heap_caps_malloc(sizeof(HistoryData), MALLOC_CAP_SPIRAM);
    String err;
    bool slow = false;
    const bool ok = result && fetchHistory(key, now, *result, err, slow);
    if (!result) err = "out of memory";
    {
      Lock g;
      History* h = findHistory(key.entity, key.hours);
      if (h && h->id == id) {
        historyLive(time(nullptr));
        h->fetching = false;
        if (h->request == request && s_credGen == credentials) {
          h->due = millis() + (ok || slow ? 15 * 60 * 1000 : 60 * 1000);
          if (ok) {
            shiftHistory(*result, h->tail.end, key.hours * 3600 / HA_HISTORY_POINTS);
            for (int i = 0; i < HA_HISTORY_POINTS; i++) {
              addHistory(*result, i, h->tail.value[i], h->tail.weight[i]);
              if (!isfinite(h->tail.low[i])) continue;
              result->low[i] = min(result->low[i], h->tail.low[i]);
              result->high[i] = max(result->high[i], h->tail.high[i]);
            }
            result->cursor = h->tail.cursor;
            result->live = h->tail.live;
            h->data = *result;
            h->version = ++s_histVersion;
          }
        }
      }
    }
    heap_caps_free(result);
    if (!ok) debugSerial.printf("HA: history %s (%uh) failed: %s\n", key.entity.c_str(), key.hours, err.c_str());
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

bool fetchViaTemplate(String& out, size_t& count, String& err) {
  out = "[";
  count = 0;
  String after;
  size_t pageSize = HA_LIST_PAGE;
  for (unsigned page = 0; page < 1000; page++) {
    const String tmpl = listPageTemplate(after, pageSize);
    char* body = nullptr;
    size_t len = 0;
    String pageErr;
    if (!renderTemplate(tmpl, body, len, pageErr)) {
      // HA refuses oversized template renders with HTTP 400. Reducing each
      // page handles installations with exceptionally long entity names.
      if (pageErr.startsWith("template answered 400") && pageSize / 2 >= HA_LIST_PAGE_MIN) {
        pageSize /= 2;
        continue;
      }
      err = pageErr;
      return false;
    }
    String json;
    size_t n = 0;
    recordsToJson(body, len, json, n);
    String last;
    const char* p = body;
    const char* end = body + len;
    while (p < end) {
      const char* first = p;
      while (p < end && *p != '\x1f' && *p != '\x1e') p++;
      if (p < end && *p == '\x1f') {
        while (first < p && (*first == ' ' || *first == '\n' || *first == '\r')) first++;
        last = "";
        last.concat(first, (unsigned)(p - first));
      }
      while (p < end && *p != '\x1e') p++;
      if (p < end) p++;
    }
    heap_caps_free(body);
    if (n) {
      if (count) out += ',';
      out += json.substring(1, json.length() - 1);
      count += n;
    }
    if (esp_task_wdt_status(nullptr) == ESP_OK) esp_task_wdt_reset();
    if (n < pageSize) { out += ']'; return true; }
    // A stalled cursor could otherwise loop forever on a malformed answer.
    if (last <= after || last.indexOf('\'') >= 0 || last.indexOf('\\') >= 0) {
      err = "invalid entity list cursor";
      return false;
    }
    after = last;
    vTaskDelay(1);
  }
  err = "the entity list does not end";
  return false;
}

// Fallback when the template endpoint is not available to this token. Slow
// on a big installation (ArduinoJson 7 deduplicates strings linearly, ~10 s
// for 1400 entities), but correct.
// Emit one validated entity at a time. The sink must report short writes or
// allocation failures; a parsed entity is not counted until it is emitted.
template<typename Sink>
bool fetchStateRecords(Sink&& emit, size_t& count, String& err) {
  HTTPClient http;
  String token;
  if (!openHa(http, "/api/states", token, err)) return false;
  const int code = http.GET();
  if (code != 200) {
    err = code == 401 ? String("token rejected") : String("Home Assistant answered ") + code;
    http.end();
    return false;
  }
  // Stream each entity rather than deserialising the whole /api/states
  // response. The latter can exhaust PSRAM and trigger the task watchdog.
  HistoryStream stream{http.getStreamPtr(), millis() + 60000};
  JsonDocument filter(psram()), doc(psram());
  filter["entity_id"] = true;
  filter["state"] = true;
  filter["attributes"]["friendly_name"] = true;
  filter["attributes"]["icon"] = true;
  filter["attributes"]["unit_of_measurement"] = true;
  count = 0;
  JsonDocument record(psram());
  String line;
  bool valid = stream.next() == '[';
  int ch = valid ? stream.next() : -1;
  while (valid && ch != ']') {
    stream.back = ch;
    if (deserializeJson(doc, stream, DeserializationOption::Filter(filter))) {
      valid = false;
      break;
    }
    const char* id = doc["entity_id"] | "";
    if (!*id) { err = "Home Assistant returned an entity without an ID"; valid = false; break; }
    record.clear();
    record["id"] = id;
    record["name"] = doc["attributes"]["friendly_name"] | "";
    record["state"] = doc["state"] | "";
    const char* icon = doc["attributes"]["icon"] | "";
    const char* unit = doc["attributes"]["unit_of_measurement"] | "";
    if (*icon) record["icon"] = icon;
    if (*unit) record["unit"] = unit;
    const size_t bytes = measureJson(record);
    line = "";
    if (record.overflowed() || !line.reserve(bytes) ||
        serializeJson(record, line) != bytes || line.length() != bytes) {
      err = "Not enough memory to encode an entity";
      valid = false;
      break;
    }
    if (!emit(line, count != 0)) {
      err = "Could not store the complete entity catalogue (memory or storage full)";
      valid = false;
      break;
    }
    if (++count % 64 == 0) {
      if (esp_task_wdt_status(nullptr) == ESP_OK) esp_task_wdt_reset();
      vTaskDelay(1);
    }
    ch = stream.next();
    if (ch == ',') ch = stream.next();
    else if (ch != ']') valid = false;
  }
  http.end();
  if (!valid) {
    if (!err.length()) err = stream.timedOut ? "Home Assistant answered too slowly" : "bad answer from Home Assistant";
    return false;
  }
  return true;  // unsorted; the portal sorts
}

bool fetchViaStates(String& out, size_t& count, String& err) {
  out = "[";
  if (!fetchStateRecords([&](const String& line, bool comma) {
    return (!comma || out.concat(',')) && out.concat(line);
  }, count, err)) return false;
  if (!out.concat(']')) {
    err = "Not enough memory to complete the entity catalogue";
    return false;
  }
  return true;
}

#if defined(BOARD_IS_JC8012P4A1C)
constexpr const char* SD_LIST = "/touchdeck/ha_entities.json";
constexpr const char* SD_LIST_TEMP = "/touchdeck/ha_entities.tmp";
constexpr const char* SD_LIST_BACKUP = "/touchdeck/ha_entities.bak";

bool writeCataloguePart(File& file, const char* data, size_t bytes) {
  return file.write(reinterpret_cast<const uint8_t*>(data), bytes) == bytes;
}
#endif

bool storeList(const String& listJson, size_t count, String& doc) {
  const time_t now = time(nullptr);
  doc = "";
  if (!doc.reserve(listJson.length() + 80) ||
      !doc.concat("{\"updated\":") ||
      !doc.concat(String((uint32_t)(now > 1609459200 ? now : 0))) ||
      !doc.concat(",\"count\":") || !doc.concat(String((unsigned)count)) ||
      !doc.concat(",\"entities\":") || !doc.concat(listJson) || !doc.concat('}')) {
    doc = "";
    return false;
  }
#if defined(BOARD_IS_JC8012P4A1C)
  // Keep picker refreshes off internal flash while DSI scans from PSRAM.
  // Reserve before assigning so a failed allocation cannot discard the old cache.
  if (!s_entityListRam.reserve(doc.length())) return false;
  s_entityListRam = doc;
  return s_entityListRam.length() == doc.length();
#else
  if (!deckFsReady()) return false;
  File f = LittleFS.open("/ha_entities.json.tmp", "w");
  if (!f) return false;
  const size_t n = f.print(doc);
  f.close();
  if (n != doc.length()) {
    LittleFS.remove("/ha_entities.json.tmp");
    return false;
  }
  LittleFS.remove(LIST_PATH);
  return LittleFS.rename("/ha_entities.json.tmp", LIST_PATH);
#endif
}

}  // namespace

bool haNumericState(const String& state, float& value) {
  char* end = nullptr;
  value = strtof(state.c_str(), &end);
  if (end != state.c_str() && end && !*end && isfinite(value)) return true;
  value = NAN;
  return false;
}

void haSetHistory(const std::vector<HaHistoryKey>& keys) {
  Lock g;
  bool changed = false;
  for (History* h : s_history) {
    bool wanted = false;
    for (const HaHistoryKey& key : keys)
      wanted = wanted || (h->key.entity == key.entity && h->key.hours == constrain(key.hours, 1, 168));
    changed = changed || (h->configured != wanted);
    h->configured = false;
  }
  for (const HaHistoryKey& key : keys) {
    changed = changed || !findHistory(key.entity, constrain(key.hours, 1, 168));
    History* h = ensureHistory(key.entity, constrain(key.hours, 1, 168));
    if (h) h->configured = true;
  }
  pruneHistory();
  if (changed) for (History* h : s_history) { h->due = 0; h->request++; }
  historyLive(time(nullptr));
  startHistoryTask();
}

void haDetailHistory(const String& entity, uint8_t hours) {
  if (!s_lock) return;
  Lock g;
  History* existing = findHistory(entity, constrain(hours, 1, 168));
  if (existing && existing->detail) return;
  for (History* h : s_history) h->detail = false;
  History* h = ensureHistory(entity, constrain(hours, 1, 168));
  if (h) h->detail = true;
  pruneHistory();
  historyLive(time(nullptr));
  startHistoryTask();
}

bool haCopyHistory(const String& entity, uint8_t hours, uint32_t& version, float* points,
                   float& low, float& high) {
  Lock g;
  History* h = findHistory(entity, hours);
  if (!h || !h->version || h->version == version) return false;
  memcpy(points, h->data.value, sizeof(h->data.value));
  low = high = NAN;
  for (int i = 0; i < HA_HISTORY_POINTS; i++) {
    if (!isfinite(h->data.low[i])) continue;
    low = isnan(low) ? h->data.low[i] : min(low, h->data.low[i]);
    high = isnan(high) ? h->data.high[i] : max(high, h->data.high[i]);
  }
  version = h->version;
  return true;
}

uint32_t haHistoryVersion() {
  Lock g;
  return s_histVersion;
}

const char* haEntityListPath() { return LIST_PATH; }

#if defined(BOARD_IS_JC8012P4A1C)
File haOpenSdEntityList() {
  if (!wallOnSd()) return File();
  auto& fs = wallFs();
  File f = fs.open(SD_LIST, "r");
  if (!f) f = fs.open(SD_LIST_BACKUP, "r"); // interrupted replacement
  return f;
}

bool haRefreshSdEntityList(String& err) {
  if (!wallOnSd()) { err = "SD card not mounted"; return false; }
  auto& fs = wallFs();
  fs.remove(SD_LIST_TEMP);
  File file = fs.open(SD_LIST_TEMP, "w");
  if (!file) { err = "Cannot create temporary entity catalogue on SD"; return false; }
  const uint32_t started = millis();
  size_t count = 0;
  static const char prefix[] = "{\"entities\":[";
  bool ok = writeCataloguePart(file, prefix, sizeof(prefix) - 1);
  if (ok) {
    ok = fetchStateRecords([&](const String& line, bool comma) {
      return (!comma || writeCataloguePart(file, ",", 1)) &&
             writeCataloguePart(file, line.c_str(), line.length());
    }, count, err);
  }
  const time_t now = time(nullptr);
  char suffix[100];
  const int n = snprintf(suffix, sizeof(suffix), "],\"updated\":%lu,\"count\":%lu}",
    (unsigned long)(now > 1609459200 ? now : 0), (unsigned long)count);
  if (ok) ok = n > 0 && (size_t)n < sizeof(suffix) && writeCataloguePart(file, suffix, n);
  const size_t bytes = file.position();
  file.flush();
  file.close();
  if (ok) {
    File check = fs.open(SD_LIST_TEMP, "r");
    ok = check && check.size() == bytes && bytes >= sizeof(prefix) - 1 + (size_t)n;
    if (check) check.close();
  }
  if (!ok) {
    fs.remove(SD_LIST_TEMP);
    if (!err.length()) err = "Could not write the complete entity catalogue to SD";
    return false;
  }
  // Keep the last good catalogue until a fully written replacement exists.
  // If power is lost between renames, the reader can still open the backup.
  if (fs.exists(SD_LIST)) {
    if (fs.exists(SD_LIST_BACKUP) && !fs.remove(SD_LIST_BACKUP)) {
      fs.remove(SD_LIST_TEMP);
      err = "Cannot remove previous catalogue backup";
      return false;
    }
    if (!fs.rename(SD_LIST, SD_LIST_BACKUP)) {
      fs.remove(SD_LIST_TEMP);
      err = "Cannot preserve previous entity catalogue";
      return false;
    }
  }
  if (!fs.rename(SD_LIST_TEMP, SD_LIST)) {
    if (fs.exists(SD_LIST_BACKUP)) fs.rename(SD_LIST_BACKUP, SD_LIST);
    fs.remove(SD_LIST_TEMP);
    err = "Cannot install refreshed entity catalogue";
    return false;
  }
  fs.remove(SD_LIST_BACKUP);
  debugSerial.printf("HA: entity list updated, %u entities, %u bytes, %u ms (SD streaming)\n",
    (unsigned)count, (unsigned)bytes, (unsigned)(millis() - started));
  return true;
}
#endif

static bool readMediaJpeg(HTTPClient& http, uint8_t*& bytes, size_t& length) {
  http.setConnectTimeout(3000);
  http.setTimeout(5000);
  constexpr size_t limit = 512 * 1024;
  if (http.GET() != 200) { http.end(); return false; }
  const int declared = http.getSize();
  if (declared == 0 || declared > (int)limit) { http.end(); return false; }
  const size_t cap = declared > 0 ? (size_t)declared : limit;
  bytes = (uint8_t*)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
  if (!bytes) { http.end(); return false; }
  auto* stream = http.getStreamPtr();
  const uint32_t started = millis();
  uint32_t last = started;
  while (stream && length < cap && millis() - started < 15000 && millis() - last < 5000) {
    int available = stream->available();
    if (available > 0) {
      const int got = stream->read(bytes + length, std::min((size_t)available, cap - length));
      if (got > 0) { length += got; last = millis(); }
    } else if (!stream->connected()) break;
    else vTaskDelay(1);
  }
  http.end();
  const bool ok = length >= 4 && (declared < 0 || length == (size_t)declared) &&
    bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[length-2] == 0xFF && bytes[length-1] == 0xD9;
  if (!ok) { free(bytes); bytes = nullptr; length = 0; }
  return ok;
}
// Worker-only bounded camera download; never expose the bearer token.
bool haCameraSnapshot(const String& entity, uint8_t*& bytes, size_t& length) {
  bytes = nullptr; length = 0;
  if (!entity.startsWith("camera.") || entity.length() <= 7 || entity.length() > 128) return false;
  for (unsigned i = 7; i < entity.length(); ++i) {
    const char c = entity[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  HTTPClient http;
  String token, error;
  const String path = "/api/camera_proxy/" + entity;
  if (!openHa(http, path.c_str(), token, error)) return false;
  return readMediaJpeg(http, bytes, length);
}
bool haMediaArtwork(const String& url, uint8_t*& bytes, size_t& length) {
  bytes = nullptr; length = 0;
  HTTPClient http;
  String token, error;
  // Credentials are only attached to relative Home Assistant proxy paths.
  if (url.startsWith("/api/") && !url.startsWith("//")) {
    if (!openHa(http, url.c_str(), token, error)) return false;
  } else if (url.startsWith("http://") || url.startsWith("https://")) {
    if (!http.begin(url)) return false;
  } else return false;
  return readMediaJpeg(http, bytes, length);
}

bool haRenderTemplate(const String& tmpl, String& out, String& err) {
  char* text = nullptr;
  size_t len = 0;
  if (!renderTemplate(tmpl, text, len, err)) return false;
  out = text;
  heap_caps_free(text);
  return true;
}

bool haFetchEntityList(String& outJson, bool refresh, String& err) {
#if defined(BOARD_IS_JC8012P4A1C)
  if (!refresh && s_entityListRam.length()) {
    outJson = s_entityListRam;
    if (outJson.length() == s_entityListRam.length()) return true;
    err = "Not enough memory to return the cached entity list";
    return false;
  }
#endif
  if (!refresh && deckFsReady() && LittleFS.exists(LIST_PATH)) {
    File f = LittleFS.open(LIST_PATH, "r");
    if (f) {
      outJson = f.readString();
      f.close();
      if (outJson.length()) return true;
    }
  }
  if (!refresh) {
    // Nothing cached yet: answer with an empty list, the portal offers the
    // update button. Fetching implicitly here would surprise with a long wait.
    outJson = "{\"updated\":0,\"count\":0,\"entities\":[]}";
    return true;
  }
  const uint32_t t0 = millis();
  String list;
  size_t count = 0;
  String why;
#if defined(BOARD_IS_JC8012P4A1C)
  // Without SD retain the RAM path, but never silently lose records.
  if (!fetchViaStates(list, count, err)) return false;
#else
  if (!fetchViaTemplate(list, count, why)) {
    debugSerial.printf("HA: template list failed (%s), falling back to /api/states\n", why.c_str());
    if (!fetchViaStates(list, count, err)) return false;
  }
#endif
  const bool cached = storeList(list, count, outJson);
  if (!outJson.length()) {
    err = "Not enough memory to assemble the complete entity catalogue";
    return false;
  }
  if (!cached) debugSerial.println("HA: could not cache the entity list");
  debugSerial.printf("HA: entity list updated, %u entities, %u bytes, %u ms\n", (unsigned)count,
                (unsigned)outJson.length(), (unsigned)(millis() - t0));
  return true;
}

}  // namespace deck
