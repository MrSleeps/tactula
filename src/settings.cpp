#include "debug_log.h"
#include "tactula_settings.h"
#include "deck_date_format.h"
#include "config.h"
#include "led.h"       // sanitizeLedPin()
#include "haptic.h"    // sanitizeHapticPin()
#include <Preferences.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <nvs.h>
#include <utility>
#include "deck_config.h"
#include <esp_mac.h>
#include "settings_nvs_migration.h"

char wifiSSID[33] = "";
char wifiPass[65] = "";
uint8_t brightness = 200;
bool manualNightSetting = false;
uint32_t nightOverrideUntil = 0;
bool manualDisplayOffSetting = false;
DisplaySettings dispSettings;
String dailyFeedId;
String dailyFeedBase = DEFAULT_DAILY_FEED_BASE;
NetworkSettings netSettings;
BacklightSettings backlightSettings;
LedSettings ledSettings;
PresenceSettings presenceSettings;
HapticSettings hapticSettings;
AudioSettings audioSettings;

bool validDailyFeedId(const String& value) {
  if (value.length() < 16 || value.length() > 64) return false;
  for (size_t i = 0; i < value.length(); ++i) {
    const char c = value[i];
    if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
        !(c >= '0' && c <= '9') && c != '-') return false;
  }
  return true;
}

bool normalizeDailyFeedBase(String& value) {
  value.trim();
  if (value.isEmpty()) {
    value = DEFAULT_DAILY_FEED_BASE;
    return true;
  }
  if (value.length() > DAILY_FEED_BASE_MAX || !value.startsWith("https://")) return false;
  const int slash = value.indexOf('/', 8);
  const size_t authorityEnd = slash < 0 ? value.length() : slash;
  const int colon = value.indexOf(':', 8);
  const size_t hostEnd = colon >= 0 && static_cast<size_t>(colon) < authorityEnd ? colon : authorityEnd;
  if (hostEnd == 8 || value[8] == '.' || value[hostEnd - 1] == '.') return false;
  for (size_t i = 8; i < hostEnd; ++i) {
    const char c = value[i];
    if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
        !(c >= '0' && c <= '9') && c != '-' && c != '.') return false;
  }
  if (hostEnd < authorityEnd) {
    const size_t digits = authorityEnd - hostEnd - 1;
    if (!digits || digits > 5) return false;
    unsigned port = 0;
    for (size_t i = hostEnd + 1; i < authorityEnd; ++i) {
      const char c = value[i];
      if (c < '0' || c > '9') return false;
      port = port * 10 + (c - '0');
    }
    if (!port || port > 65535) return false;
  }
  for (size_t i = authorityEnd; i < value.length(); ++i) {
    const char c = value[i];
    if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
        !(c >= '0' && c <= '9') && c != '-' && c != '_' && c != '.' && c != '/') return false;
  }
  while (value.endsWith("/")) value.remove(value.length() - 1);
  if (value.indexOf("/./", authorityEnd) >= 0 || value.indexOf("/../", authorityEnd) >= 0 ||
      value.endsWith("/.") || value.endsWith("/..")) return false;
  return true;
}

void normalizeWallpaperSource(DisplaySettings& display) {
  if (display.dailyMirror == 2) {
    if (display.wallSource != 0) display.wallSource = WALL_SOURCE_FEED;
    display.dailyMirror = 0;
  }
  display.wallDaily = display.wallSource != 0;
}

bool validFrameEvery(int minutes) {
  return minutes == 1 || minutes == 2 || minutes == 5 || minutes == 10 || minutes == 15 || minutes == 30;
}

static Preferences prefs;
static const char* s_settingsNamespace = NVS_NAMESPACE;
static const uint8_t BACKLIGHT_SETTINGS_VERSION = 1;
static const uint8_t LED_SETTINGS_VERSION = 2;

namespace {
// Only this explicit, versioned allowlist is eligible for migration. The
// network/authentication, controller firmware, rotation marker, strings,
// hardware blobs and fast-changing manual state remain in NVS.
struct PortableKey { const char* name; uint8_t bits; };
constexpr PortableKey kPortableKeys[] = {
    {"tscale", 16},
    {"pscale", 16},
    {"warnpct", 8},
    {"theme", 8},
    {"tacradius", 8},
    {"tacpadding", 8},
    {"gtint", 8},
    {"gblur", 8},
    {"gdim", 8},
    {"gon", 8},
    {"wevery", 8},
    {"worder", 8},
    {"wdaily", 8},
    {"wsrc", 8},
    {"dmirror", 8},
    {"dsource", 8},
    {"sdon", 8},
    {"dmax", 16},
    {"dhour", 8},
    {"dorient", 8},
    {"dcount", 8},
    {"gauto", 8},
    {"smooth", 8},
    {"tilefx", 8},
    {"fxtouch", 8},
    {"fxtoggle", 8},
    {"fxpage", 8},
    {"fxcard", 8},
    {"bright", 8},
    {"psleep", 16},
    {"pdim", 8},
    {"pframe", 8},
    {"pfevery", 8},
    {"pfclock", 8},
    {"pfclocklarge", 8},
    {"pfweathericon", 8},
    {"pfweathertemp", 8},
    {"pfclockbg", 8},
    {"pfanim", 8},
    {"pfclockmove", 8},
    {"mediaawake", 8},
    {"nt_enabled", 8},
    {"nt_persist", 8},
    {"nt_seconds", 16},
    {"nt_wake", 8},
    {"nt_quiet", 8},
    {"nt_sound", 8},
    {"nt_speech", 8},
    {"nt_title", 8},
    {"nt_style", 8},
    {"nt_local", 8},
    {"nt_remote", 8},
    {"tm_local", 8},
    {"tm_remote", 8},
    {"tm_repeat", 8},
    {"tm_dur_ms", 32},
    {"tm_quiet", 8},
    {"pnwake", 8},
    {"pnwlvl", 8},
    {"hapon", 8},
    {"happin", 8},
    {"hapstr", 8},
    {"hapms", 8},
    {"audon", 8},
    {"audnight", 8},
    {"audclk", 8},
    {"audremote", 8},
    {"tts_on", 8},
    {"tts_cache", 8},
};
constexpr const char* kPortablePath = "/tactula-settings.json";
constexpr const char* kPortableTemp = "/tactula-settings.tmp";
constexpr const char* kPortableMarker = "fssettings";
constexpr size_t kPortableMax = 8192;
// Marker 3 deliberately pauses migration after a verified downgrade restore.
uint8_t s_portableState = 0; // 0=NVS; 1=prepared; 2=active/cleanup resumable; 3=paused
bool s_portableBootVerified = false;
bool s_portableWriteFailed = false;
bool s_portablePrepareFailed = false;
bool s_portableCleanupFailed = false;
bool s_portableCleanupDone = false;
bool portableOverlaySelected() {
  return s_portableState == 1 || s_portableState == 2;
}
JsonDocument s_portable;
JsonDocument s_portableDraft;

bool validPortable(JsonDocument& doc) {
  if ((doc["schema"] | 0) != 1 || !doc["settings"].is<JsonObject>()) return false;
  JsonObjectConst entries = doc["settings"].as<JsonObjectConst>();
  if (!entries.size()) return false;
  for (JsonPairConst item : entries) {
    bool known = false;
    for (const auto& key : kPortableKeys) {
      if (strcmp(key.name, item.key().c_str())) continue;
      const uint32_t maximum = key.bits == 8 ? UINT8_MAX : key.bits == 16 ? UINT16_MAX : UINT32_MAX;
      if (!item.value().is<uint32_t>() || item.value().as<uint32_t>() > maximum) return false;
      known = true;
      break;
    }
    if (!known) return false;
  }
  return true;
}
bool readPortable(const char* path, JsonDocument& doc) {
  File file = LittleFS.open(path, "r");
  if (!file || !file.size() || file.size() > kPortableMax) return false;
  const auto err = deserializeJson(doc, file);
  file.close();
  return !err && !doc.overflowed() && validPortable(doc);
}
bool writePortable(JsonDocument& doc) {
  if (doc.overflowed() || !validPortable(doc) || measureJson(doc) > kPortableMax) return false;
  String expected;
  if (!serializeJson(doc, expected) || expected.length() != measureJson(doc)) return false;
  File file = LittleFS.open(kPortableTemp, "w");
  if (!file) return false;
  const size_t written = file.print(expected);
  file.close();
  JsonDocument check;
  String encoded;
  if (written != expected.length() || !readPortable(kPortableTemp, check) ||
      !serializeJson(check, encoded) || encoded != expected) return false;
  if (!LittleFS.rename(kPortableTemp, kPortablePath)) return false;
  check.clear(); encoded = "";
  return readPortable(kPortablePath, check) && serializeJson(check, encoded) && encoded == expected;
}
void loadPortable() {
  s_portableState = 0;
  s_portableBootVerified = false;
  s_portableWriteFailed = false;
  s_portablePrepareFailed = false;
  s_portableCleanupFailed = false;
  s_portableCleanupDone = false;
  nvs_handle_t handle;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
  if (err == ESP_OK) {
    err = nvs_get_u8(handle, kPortableMarker, &s_portableState);
    nvs_close(handle);
  }
  if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
    s_portableState = 0xff;
    s_portableWriteFailed = true;
    debugSerial.printf("Settings: migration marker unavailable: %s\n", esp_err_to_name(err));
    return;
  }
  if (!s_portableState || s_portableState == 3) return;
  if (portableOverlaySelected() &&
      deck::deckFsReady() && readPortable(kPortablePath, s_portable)) {
    s_portableBootVerified = true;
    debugSerial.println("Settings: verified LittleFS settings overlay loaded");
  } else {
    s_portableWriteFailed = true;
    debugSerial.println("Settings: LittleFS overlay unavailable; retained NVS/defaults, migration blocked");
  }
}
bool portableValue(const char* key, uint32_t& out) {
  if (!s_portableBootVerified) return false;
  JsonVariantConst value = s_portable["settings"][key];
  if (!value.is<uint32_t>()) return false;
  out = value.as<uint32_t>();
  return true;
}
uint8_t portableUChar(const char* key, uint8_t fallback) { uint32_t v; return portableValue(key, v) ? uint8_t(v) : prefs.getUChar(key, fallback); }
uint16_t portableUShort(const char* key, uint16_t fallback) { uint32_t v; return portableValue(key, v) ? uint16_t(v) : prefs.getUShort(key, fallback); }
uint32_t portableUInt(const char* key, uint32_t fallback) { uint32_t v; return portableValue(key, v) ? v : prefs.getUInt(key, fallback); }
bool portableBool(const char* key, bool fallback) { uint32_t v; return portableValue(key, v) ? v != 0 : prefs.getBool(key, fallback); }
bool portableHas(const char* key) {
  return (s_portableBootVerified && s_portable["settings"][key].is<uint32_t>()) || prefs.isKey(key);
}
bool s_portableDraftReady = false;
void putPortable(const char* key, uint32_t value, uint8_t bits) {
  if (portableOverlaySelected() || s_portableState == 0xff) {
    if (s_portableDraftReady) s_portableDraft["settings"][key] = value;
    // If the migrated file is unavailable, do not recreate or overwrite
    // reclaimed keys in NVS; credentials/other settings still work.
    return;
  }
  if (bits == 8) prefs.putUChar(key, static_cast<uint8_t>(value));
  else if (bits == 16) prefs.putUShort(key, static_cast<uint16_t>(value));
  else prefs.putUInt(key, value);
}
void beginPortableSave() {
  s_portableDraftReady = s_portableBootVerified && s_portableDraft.set(s_portable);
  if (s_portableBootVerified && !s_portableDraftReady) {
    s_portableWriteFailed = true;
    debugSerial.println("Settings: unable to allocate complete LittleFS settings draft");
  }
}
void finishPortableSave() {
  if (!s_portableBootVerified) return;
  if (s_portableDraftReady && writePortable(s_portableDraft)) {
    s_portable = std::move(s_portableDraft);
    s_portableWriteFailed = false;
  } else {
    s_portableWriteFailed = true;
    debugSerial.println("Settings: LittleFS settings save failed; previous verified file retained when possible");
  }
  s_portableDraftReady = false;
  s_portableDraft.clear();
}
esp_err_t readPortableNvs(nvs_handle_t handle, const PortableKey& key, uint32_t& value) {
  if (key.bits == 8) {
    uint8_t v = 0; const auto err = nvs_get_u8(handle, key.name, &v); value = v; return err;
  }
  if (key.bits == 16) {
    uint16_t v = 0; const auto err = nvs_get_u16(handle, key.name, &v); value = v; return err;
  }
  return nvs_get_u32(handle, key.name, &value);
}
} // namespace

const char* portableSettingsStatus() {
  if (s_portableWriteFailed) return "error";
  if (s_portablePrepareFailed) return "prepare_failed";
  if (s_portableCleanupFailed) return "cleanup_pending";
  if (s_portableState == 3) return "paused";
  if (s_portableState == 2 && s_portableCleanupDone) return "active";
  if (portableOverlaySelected()) return s_portableBootVerified ? "verified" : "prepared";
  return "nvs";
}

bool preparePortableSettings(String& error) {
  if ((s_portableState != 0 && s_portableState != 3) || s_portableWriteFailed ||
      strcmp(s_settingsNamespace, NVS_NAMESPACE)) {
    error = "Settings migration already started or legacy settings are still active."; return false;
  }
  if (!deck::deckFsReady()) { error = "Internal filesystem unavailable."; return false; }
  nvs_handle_t handle;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
  if (err != ESP_OK) { error = esp_err_to_name(err); return false; }
  uint8_t rotation = 0;
  if (nvs_get_u8(handle, "rot", &rotation) != ESP_OK) {
    nvs_close(handle);
    error = "Complete the existing display settings migration first."; return false;
  }
  JsonDocument candidate;
  candidate["schema"] = 1;
  JsonObject entries = candidate["settings"].to<JsonObject>();
  for (const auto& key : kPortableKeys) {
    uint32_t value = 0;
    err = readPortableNvs(handle, key, value);
    if (err == ESP_ERR_NVS_NOT_FOUND) continue;
    if (err != ESP_OK) { error = String(key.name) + ": " + esp_err_to_name(err); break; }
    entries[key.name] = value;
  }
  nvs_close(handle);
  if (error.length()) return false;
  if (!entries.size()) { error = "No eligible saved scalar settings."; return false; }
  if (!writePortable(candidate)) { error = "Settings file write/read-back verification failed."; return false; }
  Preferences flag;
  if (!flag.begin(NVS_NAMESPACE, false)) { error = "Cannot open migration marker."; return false; }
  const bool saved = flag.putUChar(kPortableMarker, 1) == 1 && flag.getUChar(kPortableMarker, 0) == 1;
  flag.end();
  if (!saved) { error = "Cannot persist migration marker; original settings were not removed."; return false; }
  s_portableState = 1;
  s_portablePrepareFailed = false;
  return true;
}

// Called before settings are read and before the display driver starts.
// Fresh/unconfigured devices and intentional downgrade restores are left alone.
static void preparePortableAutomatically() {
  if (s_portableState != 0 || s_portableWriteFailed ||
      strcmp(s_settingsNamespace, NVS_NAMESPACE)) return;
  nvs_handle_t handle;
  const auto open = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
  if (open == ESP_ERR_NVS_NOT_FOUND) return;
  if (open != ESP_OK) {
    s_portablePrepareFailed = true;
    debugSerial.printf("Settings: automatic migration inspection deferred: %s\n", esp_err_to_name(open));
    return;
  }
  uint8_t rotation = 0;
  const auto rotationResult = nvs_get_u8(handle, "rot", &rotation);
  bool eligible = false;
  if (rotationResult == ESP_OK) {
    for (const auto& key : kPortableKeys) {
      uint32_t value = 0;
      const auto result = readPortableNvs(handle, key, value);
      if (result != ESP_ERR_NVS_NOT_FOUND) { eligible = true; break; }
    }
  }
  nvs_close(handle);
  if (!eligible) return;
  String error;
  if (!preparePortableSettings(error)) {
    s_portablePrepareFailed = true;
    debugSerial.printf("Settings: automatic migration deferred: %s\n", error.c_str());
    return;
  }
  // Read the durable marker and file afresh. The normal settings loader below
  // will actually use the overlay during this boot, not merely compare files.
  loadPortable();
  if (s_portableBootVerified)
    debugSerial.println("Settings: automatic migration prepared; original NVS keys retained until healthy runtime");
}

bool reclaimPortableSettings(String& error) {
  if ((s_portableState != 1 && s_portableState != 2) || !s_portableBootVerified || s_portableWriteFailed) {
    error = "Boot successfully with the verified file before reclaiming entries."; return false;
  }
  JsonDocument disk;
  String current, check;
  if (!readPortable(kPortablePath, disk) || !serializeJson(s_portable, current) ||
      !serializeJson(disk, check) || current != check) {
    error = "Settings file verification failed; NVS retained."; return false;
  }
  nvs_handle_t handle;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
  if (err != ESP_OK) { error = esp_err_to_name(err); return false; }
  // Persist active mode before deleting anything. Each removed key is
  // independently present in the verified file. A partial cleanup is safe.
  if (s_portableState == 1) {
    err = nvs_set_u8(handle, kPortableMarker, 2);
    if (err == ESP_OK) err = nvs_commit(handle);
  }
  if (err == ESP_OK) {
    s_portableState = 2;
    for (const auto& key : kPortableKeys) {
      if (!disk["settings"][key.name].is<uint32_t>()) continue;
      // Avoid needless flash writes on subsequent boots after cleanup.
      uint32_t stored = 0;
      err = readPortableNvs(handle, key, stored);
      if (err == ESP_ERR_NVS_NOT_FOUND) { err = ESP_OK; continue; }
      if (err != ESP_OK) break;
      err = nvs_erase_key(handle, key.name);
      if (err == ESP_ERR_NVS_NOT_FOUND) { err = ESP_OK; continue; }
      if (err != ESP_OK) break;
      err = nvs_commit(handle);
      if (err != ESP_OK) break;
    }
  }
  nvs_close(handle);
  if (err != ESP_OK) { error = esp_err_to_name(err); return false; }
  s_portableCleanupDone = true;
  return true;
}

bool portableSettingsNeedsMaintenance() {
  return portableOverlaySelected() && s_portableBootVerified &&
         !s_portableWriteFailed && !s_portableCleanupDone && !s_portableCleanupFailed;
}

void finishPortableSettingsMigration() {
  if (!portableSettingsNeedsMaintenance()) return;
  String error;
  if (reclaimPortableSettings(error)) {
    debugSerial.println("Settings: automatic migration complete; verified NVS entries reclaimed");
  } else {
    // No hot-loop retry; the next healthy boot resumes the allowlisted cleanup.
    s_portableCleanupFailed = true;
    debugSerial.printf("Settings: migration cleanup deferred until next boot: %s\n", error.c_str());
  }
}

bool restorePortableSettings(String& error) {
  if (!portableOverlaySelected() || !s_portableBootVerified || s_portableWriteFailed) {
    error = "A verified, readable settings file is required."; return false;
  }
  JsonDocument disk;
  String current, check;
  if (!readPortable(kPortablePath, disk) || !serializeJson(s_portable, current) ||
      !serializeJson(disk, check) || current != check) {
    error = "Settings file verification failed; nothing restored."; return false;
  }
  nvs_handle_t handle;
  esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
  if (err != ESP_OK) { error = esp_err_to_name(err); return false; }
  // Keep the overlay authoritative until every value has been restored.
  for (const auto& key : kPortableKeys) {
    JsonVariantConst item = disk["settings"][key.name];
    if (!item.is<uint32_t>()) continue;
    const uint32_t value = item.as<uint32_t>();
    uint32_t stored = 0;
    if (readPortableNvs(handle, key, stored) == ESP_OK && stored == value) continue;
    if (key.bits == 8) err = nvs_set_u8(handle, key.name, static_cast<uint8_t>(value));
    else if (key.bits == 16) err = nvs_set_u16(handle, key.name, static_cast<uint16_t>(value));
    else err = nvs_set_u32(handle, key.name, value);
    if (err == ESP_OK) err = nvs_commit(handle);
    if (err != ESP_OK) break;
    err = readPortableNvs(handle, key, stored);
    if (err == ESP_OK && stored != value) err = ESP_FAIL;
    if (err != ESP_OK) break;
  }
  if (err == ESP_OK) {
    // A restored device must not immediately migrate again on restart.
    err = nvs_set_u8(handle, kPortableMarker, 3);
    if (err == ESP_OK) err = nvs_commit(handle);
  }
  nvs_close(handle);
  if (err != ESP_OK) {
    error = String("Restore incomplete; LittleFS remains authoritative: ") + esp_err_to_name(err);
    return false;
  }
  s_portableState = 3;
  s_portableBootVerified = false;
  s_portableCleanupDone = false;
  s_portableCleanupFailed = false;
  s_portable.clear();
  return true;
}


// ---------------------------------------------------------------------------
//  StatNode migration
// ---------------------------------------------------------------------------
// StatNode's display blob, only to read rotation and the metric scales from a
// device that ran it. Must stay byte-identical to StatNode 1.3.0.
struct LegacyGaugeColors {
  uint16_t arc, label, value;
};
struct LegacyDisplaySettings {
  uint8_t  rotation;
  uint16_t bgColor, trackColor, progressBarColor;
  bool     animatedBar, smallLabels, invertColors, cydPanelClassic, pongClock;
  uint16_t tempScaleMax, powerScaleW;
  uint8_t  gaugeSmoothing;
  uint16_t warnColor;
  uint8_t  warnThresholdPct;
  uint16_t clockTimeColor, clockDateColor;
  bool     hideClockDate;
  LegacyGaugeColors progress, gauge;
};

// StatNode face, clock, touch pad and theme keys TouchDeck does not use.
static const char* const kLegacyKeys[] = {
  "disp", "gauges", "labels", "gauges1", "labels1", "gauges2", "labels2",
  "pages", "touch", "theme", "style", "facever", "layout", "surface",
  "duobands", "duorows", "clockface", "sparks", "chartsm", "glasstheme",
  "glossa", "glossbow", "chartfill",
};

// Called with prefs open read-write when no "rot" key exists yet.
static void migrateFromStatNode() {
  if (prefs.getBytesLength("disp") == sizeof(LegacyDisplaySettings)) {
    LegacyDisplaySettings old;
    prefs.getBytes("disp", &old, sizeof(old));
    dispSettings.rotation = old.rotation & 3;
    dispSettings.tempScaleMax = old.tempScaleMax;
    dispSettings.powerScaleW = old.powerScaleW;
    dispSettings.warnThresholdPct = old.warnThresholdPct;
    debugSerial.println("Settings: display settings taken over from StatNode");
  }
  // "rot" marks the migration done, so it is written last and the legacy keys
  // go only after every new key is stored.
  const bool ok = prefs.putUShort("tscale", dispSettings.tempScaleMax) &&
                  prefs.putUShort("pscale", dispSettings.powerScaleW) &&
                  prefs.putUChar("warnpct", dispSettings.warnThresholdPct) &&
                  prefs.putUChar("rot", dispSettings.rotation);
  if (!ok) return;
  for (const char* key : kLegacyKeys)
    if (prefs.isKey(key)) prefs.remove(key);
}

// ---------------------------------------------------------------------------
//  Defaults
// ---------------------------------------------------------------------------
bool validDailyMax(int count) {
  return count == 50 || count == 100 || count == 200 || count == 500;
}

bool validWallEvery(int minutes) {
  return minutes == 0 || minutes == 1 || minutes == 2 || minutes == 5 ||
         minutes == 10 || minutes == 15 || minutes == 30 || minutes == 60;
}

void defaultDisplaySettings(DisplaySettings& ds) {
#if defined(BOARD_IS_WAVESHARE_7B)
  ds.rotation         = 1;   // landscape, mapped to native EK79007 rotation 0
#elif defined(BOARD_IS_JC8012P4A1C)
  ds.rotation         = 3;   // landscape, matching the validated panel orientation
#else
  ds.rotation         = 1;   // landscape
#endif
  ds.tempScaleMax     = GAUGE_TEMP_SCALE_DEFAULT;
  ds.powerScaleW      = GAUGE_POWER_SCALE_DEFAULT;
  ds.warnThresholdPct = 90;
  ds.theme            = normalizeDisplayTheme(THEME_GLASS);
  ds.glassTint        = 40;  // Glass/Tactula opacity
  ds.glassBlur        = 12;  // Only used by wallpaper themes
  ds.glassDim         = 25;
  ds.glassOn          = 80;
  ds.wallEvery        = 5;
  ds.wallOrder        = 0;
  ds.wallDaily        = false;
  ds.wallSource       = 0;
  ds.dailyMirror      = 0;
  ds.sdCard           = false;
  ds.dailyMax         = 100;
  ds.dailyHour        = 3;
  ds.dailyOrient      = 0;
  ds.dailyCount       = 12;
  ds.glassAutoText    = false;
  ds.smoothCharts     = true;
  ds.tileFx           = 0;
  ds.fxTouch = ds.fxToggle = ds.fxPage = ds.fxCard = 0;
}

void defaultBacklightSettings(BacklightSettings& bs) {
  memset(&bs, 0, sizeof(bs));
  bs.version = BACKLIGHT_SETTINGS_VERSION;
  bs.nightBrightness = 32;
  bs.nightStartMinute = 22 * 60;
  bs.nightEndMinute = 7 * 60;
}

void defaultLedSettings(LedSettings& ls) {
  ls.version = LED_SETTINGS_VERSION;
  ls.enabled = 0;
  ls.pin = LED_DEFAULT_PIN;
  ls.brightness = 160;
  ls.nightEnabled = 1;
  ls.nightBrightness = 24;
  ls.followDisplay = 1;
  ls.nightStartMinute = 22 * 60;
  ls.nightEndMinute = 7 * 60;
}

void deviceIdentitySuffix(char out[7]) {
  uint8_t mac[6] = {};
#if defined(BOARD_IS_JC8012P4A1C)
  esp_efuse_mac_get_default(mac);
#else
  if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) esp_efuse_mac_get_default(mac);
#endif
  snprintf(out, 7, "%02x%02x%02x", (unsigned)mac[3], (unsigned)mac[4], (unsigned)mac[5]);
}

void defaultNetworkSettings(NetworkSettings& ns) {
  memset(&ns, 0, sizeof(ns));
  ns.useDHCP = true;
  ns.showIPAtStartup = true;
  ns.use24h = true;
  ns.mdnsEnabled = true;
  // Default includes a stable device-specific suffix so multiple tactula devices
  // do not advertise the same DHCP and mDNS hostname.
  ns.timezoneIndex = TZ_MODE_AUTO;
  sanitizeHostname("", ns.hostname, sizeof(ns.hostname));
}

// ---------------------------------------------------------------------------
//  Persistence. Blobs are taken only when size (and version) match.
// ---------------------------------------------------------------------------
static uint16_t clampScale(uint16_t v, uint16_t def) { return v ? v : def; }

void loadSettings() {
  // Migrate before reading Wi-Fi and display settings; on failure use the old
  // namespace without disturbing the contents of either namespace.
  s_settingsNamespace = migrateSettingsNamespace() ? NVS_NAMESPACE : NVS_NAMESPACE_LEGACY;
  loadPortable();
  preparePortableAutomatically();
  defaultDisplaySettings(dispSettings);
  defaultNetworkSettings(netSettings);
  defaultBacklightSettings(backlightSettings);
  defaultLedSettings(ledSettings);

  prefs.begin(s_settingsNamespace, false);
  if (!prefs.isKey("rot")) {
    migrateFromStatNode();
  } else {
    dispSettings.rotation = prefs.getUChar("rot", dispSettings.rotation) & 3;
    dispSettings.tempScaleMax = portableUShort("tscale", dispSettings.tempScaleMax);
    dispSettings.powerScaleW = portableUShort("pscale", dispSettings.powerScaleW);
    dispSettings.warnThresholdPct = portableUChar("warnpct", dispSettings.warnThresholdPct);
  }
  dispSettings.theme = normalizeDisplayTheme(portableUChar("theme", dispSettings.theme));
  dispSettings.tactulaRadius = min<uint8_t>(portableUChar("tacradius", dispSettings.tactulaRadius), TACTULA_RADIUS_MAX);
  dispSettings.tactulaPadding = min<uint8_t>(portableUChar("tacpadding", dispSettings.tactulaPadding), TACTULA_PADDING_MAX);
  dispSettings.glassTint = min<uint8_t>(portableUChar("gtint", dispSettings.glassTint), 100);
  dispSettings.glassBlur = min<uint8_t>(portableUChar("gblur", dispSettings.glassBlur), 24);
  dispSettings.glassDim = min<uint8_t>(portableUChar("gdim", dispSettings.glassDim), 100);
  dispSettings.glassOn = constrain(portableUChar("gon", dispSettings.glassOn), 20, 100);
  dispSettings.wallEvery = portableUChar("wevery", 5);
  if (!validWallEvery(dispSettings.wallEvery)) dispSettings.wallEvery = 5;
  dispSettings.wallOrder = min<uint8_t>(portableUChar("worder", 0), 1);
  dispSettings.wallSource = portableHas("wsrc") ? min<uint8_t>(portableUChar("wsrc", 0), WALL_SOURCE_FEED)
                                               : portableBool("wdaily", false) ? 1 : 0;
  dispSettings.dailyMirror = min<uint8_t>(portableUChar("dsource", portableBool("dmirror", false) ? 1 : 0), 2);
  normalizeWallpaperSource(dispSettings);
  dailyFeedId = prefs.getString("dfeedid", "");
  dailyFeedBase = prefs.getString("dfeedbase", DEFAULT_DAILY_FEED_BASE);
  if (!normalizeDailyFeedBase(dailyFeedBase)) {
    // An invalid stored address must not send a private key to the default host.
    dailyFeedId = "";
    dailyFeedBase = DEFAULT_DAILY_FEED_BASE;
  }
  dispSettings.sdCard = portableBool("sdon", false);
  dispSettings.dailyMax = portableUShort("dmax", 100);
  if (!validDailyMax(dispSettings.dailyMax)) dispSettings.dailyMax = 100;
  dispSettings.dailyHour = min<uint8_t>(portableUChar("dhour", 3), 23);
  dispSettings.dailyOrient = min<uint8_t>(portableUChar("dorient", 0), 2);
  dispSettings.dailyCount = constrain(portableUChar("dcount", 12), 1, DAILY_MAX_COUNT);
  dispSettings.glassAutoText = portableBool("gauto", false);
  dispSettings.smoothCharts = portableBool("smooth", true);
  dispSettings.tileFx = min<uint8_t>(portableUChar("tilefx", 0), 5);
  dispSettings.fxTouch = min<uint8_t>(portableUChar("fxtouch", 0), 4);
  dispSettings.fxToggle = min<uint8_t>(portableUChar("fxtoggle", 0), 4);
  dispSettings.fxPage = min<uint8_t>(portableUChar("fxpage", 0), 4);
  dispSettings.fxCard = min<uint8_t>(portableUChar("fxcard", 0), 3);
  if (prefs.getBytesLength("net") == sizeof(NetworkSettings))
    prefs.getBytes("net", &netSettings, sizeof(NetworkSettings));
  if (prefs.getBytesLength("backlight") == sizeof(BacklightSettings)) {
    BacklightSettings stored;
    prefs.getBytes("backlight", &stored, sizeof(stored));
    if (stored.version == BACKLIGHT_SETTINGS_VERSION) backlightSettings = stored;
  }
  const size_t ledLen = prefs.getBytesLength("led");
  if (ledLen == sizeof(LedSettings)) {
    LedSettings stored;
    prefs.getBytes("led", &stored, sizeof(stored));
    if (stored.version == LED_SETTINGS_VERSION) ledSettings = stored;
  } else if (ledLen == offsetof(LedSettings, nightStartMinute)) {
    LedSettings stored = ledSettings;
    prefs.getBytes("led", &stored, ledLen);
    if (stored.version == 1) {
      stored.version = LED_SETTINGS_VERSION;
      stored.nightStartMinute = backlightSettings.nightStartMinute;
      stored.nightEndMinute = backlightSettings.nightEndMinute;
      if (!backlightSettings.nightEnabled) stored.nightEnabled = 0;
      ledSettings = stored;
    }
  }
  prefs.getString("ssid", wifiSSID, sizeof(wifiSSID));
  prefs.getString("pass", wifiPass, sizeof(wifiPass));
  brightness = portableUChar("bright", 200);
  manualNightSetting = prefs.getBool("manualnight", false);
  nightOverrideUntil = prefs.getUInt("nightoverride", 0);
  manualDisplayOffSetting = prefs.getBool("manualoff", false);
  presenceSettings.sleepMin = min<uint16_t>(portableUShort("psleep", 0), 1440);
  presenceSettings.dimPct = min<uint8_t>(portableUChar("pdim", 0), 100);
  presenceSettings.frame = portableBool("pframe", false);
  presenceSettings.frameEvery = portableUChar("pfevery", 5);
  if (!validFrameEvery(presenceSettings.frameEvery)) presenceSettings.frameEvery = 5;
  presenceSettings.frameClock = portableBool("pfclock", true);
  presenceSettings.frameClockLarge = portableBool("pfclocklarge", false);
  presenceSettings.frameWeatherIcon = portableBool("pfweathericon", true);
  presenceSettings.frameWeatherEntity = prefs.getString("pfweatherent", "");
  if (!presenceSettings.frameWeatherEntity.startsWith("weather.") || presenceSettings.frameWeatherEntity.length() > 80)
    presenceSettings.frameWeatherEntity = "";
  presenceSettings.frameWeatherTemperature = min<uint8_t>(portableUChar("pfweathertemp", 0), 2);
  presenceSettings.frameClockBackground = portableBool("pfclockbg", true);
  presenceSettings.frameAnim = portableBool("pfanim", true);
  presenceSettings.frameClockMove = portableBool("pfclockmove", true);
  presenceSettings.mediaKeepAwake = portableBool("mediaawake", false);
  presenceSettings.notifyEnabled = portableBool("nt_enabled", true);
  presenceSettings.notifyPersistent = portableBool("nt_persist", false);
  presenceSettings.notifySeconds = constrain(portableUShort("nt_seconds", 6), 3, 120);
  presenceSettings.notifyWake = portableBool("nt_wake", true);
  presenceSettings.notifyQuiet = portableBool("nt_quiet", true);
  presenceSettings.notifySound = portableBool("nt_sound", false);
  presenceSettings.notifySpeechMode = min<uint8_t>(portableUChar("nt_speech", 0), 2);
  presenceSettings.notifySpeakTitle = portableBool("nt_title", false);
  presenceSettings.notifyStyle = min<uint8_t>(portableUChar("nt_style", 0), 3);
  presenceSettings.timerLocal = portableBool("tm_local", true);
  presenceSettings.timerLocalFile = prefs.getString("tm_local_file", "");
  presenceSettings.timerRemote = portableBool("tm_remote", false);
  presenceSettings.timerRepeat = portableBool("tm_repeat", false);
  presenceSettings.timerDurationMs = portableUInt("tm_dur_ms", 0);
  presenceSettings.timerQuiet = portableBool("tm_quiet", false);
  presenceSettings.timerPlayer = prefs.getString("tm_player", "");
  presenceSettings.timerMedia = prefs.getString("tm_media", "");
  presenceSettings.notifyLocal = portableBool("nt_local", presenceSettings.timerLocal);
  presenceSettings.notifyRemote = portableBool("nt_remote", presenceSettings.timerRemote);
  presenceSettings.notifyLocalFile = prefs.getString("nt_file", presenceSettings.timerLocalFile);
  presenceSettings.notifyPlayer = prefs.getString("nt_player", presenceSettings.timerPlayer);
  presenceSettings.notifyMedia = prefs.getString("nt_media", presenceSettings.timerMedia);
  presenceSettings.nightWake = portableBool("pnwake", false);
  presenceSettings.nightWakeLevel = portableUChar("pnwlvl", 128);
  hapticSettings.enabled = portableBool("hapon", false);
  hapticSettings.pin = portableUChar("happin", 0);
  hapticSettings.strength = constrain(portableUChar("hapstr", 100), HAPTIC_MIN_STRENGTH, 100);
  hapticSettings.pulseMs = constrain(portableUChar("hapms", 40), HAPTIC_MIN_MS, HAPTIC_MAX_MS);
  audioSettings.enabled = portableBool("audon", false);
  audioSettings.volume = min<uint8_t>(prefs.getUChar("audvol", 70), 100);
  audioSettings.nightMute = portableBool("audnight", true);
  audioSettings.click = portableBool("audclk", false);
  audioSettings.remoteEnabled = portableBool("audremote", true);
  // Keep this new option in NVS: older firmware rejects unknown overlay keys.
  audioSettings.remoteAnnounce = prefs.getBool("audannounce", false);
  audioSettings.ttsEnabled = portableBool("tts_on", false);
  audioSettings.ttsCache = portableBool("tts_cache", true);
  audioSettings.ttsProvider = prefs.getString("tts_provider", "");
  audioSettings.ttsPlayer = prefs.getString("tts_player", "");
  audioSettings.ttsLanguage = prefs.getString("tts_lang", "");
  audioSettings.ttsVoice = prefs.getString("tts_voice", "");
  audioSettings.defaultPlayer = prefs.getString("audplayer",
      presenceSettings.timerPlayer.length() ? presenceSettings.timerPlayer : presenceSettings.notifyPlayer);
  // isKey first: getString logs a missing key.
  // Entity ids, comma-separated.
  const String ids = prefs.getString("pent", "");
  for (size_t i = 0, from = 0; i < MAX_PRESENCE_ENTITIES && from < ids.length(); i++) {
    int comma = ids.indexOf(',', from);
    if (comma < 0) comma = ids.length();
    presenceSettings.entities[i] = ids.substring(from, comma);
    from = comma + 1;
  }
  prefs.end();

  dispSettings.tempScaleMax = clampScale(dispSettings.tempScaleMax, GAUGE_TEMP_SCALE_DEFAULT);
  dispSettings.powerScaleW = clampScale(dispSettings.powerScaleW, GAUGE_POWER_SCALE_DEFAULT);
  if (dispSettings.warnThresholdPct > 100) dispSettings.warnThresholdPct = 90;
  backlightSettings.nightEnabled = backlightSettings.nightEnabled ? 1 : 0;
  if (backlightSettings.nightStartMinute >= 24 * 60) backlightSettings.nightStartMinute = 22 * 60;
  if (backlightSettings.nightEndMinute >= 24 * 60) backlightSettings.nightEndMinute = 7 * 60;
  if (!validSystemDateFormat(netSettings.dateFormat)) netSettings.dateFormat = 0;
  netSettings.hostname[sizeof(netSettings.hostname) - 1] = '\0';
  // Previously saved hostnames may lack the product prefix. Keep their
  // suffix but normalize the effective name before WiFi initializes.
  char normalizedHost[sizeof(netSettings.hostname)];
  sanitizeHostname(netSettings.hostname, normalizedHost, sizeof(normalizedHost));
  strlcpy(netSettings.hostname, normalizedHost, sizeof(netSettings.hostname));
  netSettings.timezoneStr[sizeof(netSettings.timezoneStr) - 1] = '\0';
  // Old firmware did not use timezoneIndex. Keep explicitly configured rules.
  if (netSettings.timezoneIndex != TZ_MODE_AUTO && netSettings.timezoneIndex != TZ_MODE_MANUAL)
    netSettings.timezoneIndex = netSettings.timezoneStr[0] ? TZ_MODE_MANUAL : TZ_MODE_AUTO;
  sanitizeLedPin();
  sanitizeHapticPin();
}

void saveManualNightSetting() {
  Preferences nightPrefs;
  if (!nightPrefs.begin(s_settingsNamespace, false)) {
    debugSerial.println("Display: could not open settings for manual night mode");
    return;
  }
  if (!nightPrefs.putBool("manualnight", manualNightSetting))
    debugSerial.println("Display: could not save manual night mode");
  if (nightPrefs.putUInt("nightoverride", nightOverrideUntil) != sizeof(uint32_t))
    debugSerial.println("Display: could not save night override");
  nightPrefs.end();
}

void saveManualDisplayOffSetting() {
  Preferences displayPrefs;
  if (!displayPrefs.begin(s_settingsNamespace, false)) {
    debugSerial.println("Display: could not open settings for manual screen state");
    return;
  }
  if (!displayPrefs.putBool("manualoff", manualDisplayOffSetting))
    debugSerial.println("Display: could not save manual screen state");
  displayPrefs.end();
}

bool saveAudioVolume(uint8_t volume) {
  if(volume>100)return false;
  if(audioSettings.volume==volume)return true;
  Preferences audioPrefs;
  if(!audioPrefs.begin(s_settingsNamespace,false))return false;
  const bool ok=audioPrefs.putUChar("audvol",volume)==sizeof(uint8_t);
  audioPrefs.end();
  if(ok)audioSettings.volume=volume;
  return ok;
}

void saveSettings() {
  char normalizedHost[sizeof(netSettings.hostname)];
  sanitizeHostname(netSettings.hostname, normalizedHost, sizeof(normalizedHost));
  strlcpy(netSettings.hostname, normalizedHost, sizeof(netSettings.hostname));
  sanitizeLedPin();
  sanitizeHapticPin();
  prefs.begin(s_settingsNamespace, false);
  beginPortableSave();
  prefs.putUChar("rot", dispSettings.rotation);
  putPortable("tscale", dispSettings.tempScaleMax, 16);
  putPortable("pscale", dispSettings.powerScaleW, 16);
  putPortable("warnpct", dispSettings.warnThresholdPct, 8);
  putPortable("theme", dispSettings.theme, 8);
  putPortable("tacradius", dispSettings.tactulaRadius, 8);
  putPortable("tacpadding", dispSettings.tactulaPadding, 8);
  putPortable("gtint", dispSettings.glassTint, 8);
  putPortable("gblur", dispSettings.glassBlur, 8);
  putPortable("gdim", dispSettings.glassDim, 8);
  putPortable("gon", dispSettings.glassOn, 8);
  putPortable("wevery", dispSettings.wallEvery, 8);
  putPortable("worder", dispSettings.wallOrder, 8);
  putPortable("wdaily", dispSettings.wallSource != 0, 8);
  putPortable("wsrc", dispSettings.wallSource, 8);
  putPortable("dmirror", dispSettings.dailyMirror == 1, 8);
  putPortable("dsource", dispSettings.dailyMirror, 8);
  prefs.putString("dfeedid", dailyFeedId);
  prefs.putString("dfeedbase", dailyFeedBase);
  putPortable("sdon", dispSettings.sdCard, 8);
  putPortable("dmax", dispSettings.dailyMax, 16);
  putPortable("dhour", dispSettings.dailyHour, 8);
  putPortable("dorient", dispSettings.dailyOrient, 8);
  putPortable("dcount", dispSettings.dailyCount, 8);
  putPortable("gauto", dispSettings.glassAutoText, 8);
  putPortable("smooth", dispSettings.smoothCharts, 8);
  putPortable("tilefx", dispSettings.tileFx, 8);
  putPortable("fxtouch", dispSettings.fxTouch, 8);
  putPortable("fxtoggle", dispSettings.fxToggle, 8);
  putPortable("fxpage", dispSettings.fxPage, 8);
  putPortable("fxcard", dispSettings.fxCard, 8);
  prefs.putBytes("net", &netSettings, sizeof(NetworkSettings));
  prefs.putBytes("backlight", &backlightSettings, sizeof(BacklightSettings));
  prefs.putBytes("led", &ledSettings, sizeof(LedSettings));
  prefs.putString("ssid", wifiSSID);
  prefs.putString("pass", wifiPass);
  putPortable("bright", brightness, 8);
  putPortable("psleep", presenceSettings.sleepMin, 16);
  putPortable("pdim", presenceSettings.dimPct, 8);
  putPortable("pframe", presenceSettings.frame, 8);
  putPortable("pfevery", presenceSettings.frameEvery, 8);
  putPortable("pfclock", presenceSettings.frameClock, 8);
  putPortable("pfclocklarge", presenceSettings.frameClockLarge, 8);
  putPortable("pfweathericon", presenceSettings.frameWeatherIcon, 8);
  prefs.putString("pfweatherent", presenceSettings.frameWeatherEntity);
  putPortable("pfweathertemp", presenceSettings.frameWeatherTemperature, 8);
  putPortable("pfclockbg", presenceSettings.frameClockBackground, 8);
  putPortable("pfanim", presenceSettings.frameAnim, 8);
  putPortable("pfclockmove", presenceSettings.frameClockMove, 8);
  putPortable("mediaawake", presenceSettings.mediaKeepAwake, 8);
  putPortable("nt_enabled", presenceSettings.notifyEnabled, 8);
  putPortable("nt_persist", presenceSettings.notifyPersistent, 8);
  putPortable("nt_seconds", presenceSettings.notifySeconds, 16);
  putPortable("nt_wake", presenceSettings.notifyWake, 8);
  putPortable("nt_quiet", presenceSettings.notifyQuiet, 8);
  putPortable("nt_sound", presenceSettings.notifySound, 8);
  putPortable("nt_speech", presenceSettings.notifySpeechMode, 8);
  putPortable("nt_title", presenceSettings.notifySpeakTitle, 8);
  putPortable("nt_style", presenceSettings.notifyStyle, 8);
  putPortable("nt_local", presenceSettings.notifyLocal, 8);
  putPortable("nt_remote", presenceSettings.notifyRemote, 8);
  prefs.putString("nt_file", presenceSettings.notifyLocalFile);
  prefs.putString("nt_player", presenceSettings.notifyPlayer);
  prefs.putString("nt_media", presenceSettings.notifyMedia);
  putPortable("tm_local", presenceSettings.timerLocal, 8);
  prefs.putString("tm_local_file", presenceSettings.timerLocalFile);
  putPortable("tm_remote", presenceSettings.timerRemote, 8);
  putPortable("tm_repeat", presenceSettings.timerRepeat, 8);
  putPortable("tm_dur_ms", presenceSettings.timerDurationMs, 32);
  putPortable("tm_quiet", presenceSettings.timerQuiet, 8);
  prefs.putString("tm_player", presenceSettings.timerPlayer);
  prefs.putString("tm_media", presenceSettings.timerMedia);
  putPortable("pnwake", presenceSettings.nightWake, 8);
  putPortable("pnwlvl", presenceSettings.nightWakeLevel, 8);
  putPortable("hapon", hapticSettings.enabled, 8);
  putPortable("happin", hapticSettings.pin, 8);
  putPortable("hapstr", hapticSettings.strength, 8);
  putPortable("hapms", hapticSettings.pulseMs, 8);
  putPortable("audon", audioSettings.enabled, 8);
  prefs.putUChar("audvol", audioSettings.volume);
  putPortable("audnight", audioSettings.nightMute, 8);
  putPortable("audclk", audioSettings.click, 8);
  putPortable("audremote", audioSettings.remoteEnabled, 8);
  prefs.putBool("audannounce", audioSettings.remoteAnnounce);
  putPortable("tts_on", audioSettings.ttsEnabled, 8);
  putPortable("tts_cache", audioSettings.ttsCache, 8);
  prefs.putString("tts_provider", audioSettings.ttsProvider);
  prefs.putString("tts_player", audioSettings.ttsPlayer);
  prefs.putString("tts_lang", audioSettings.ttsLanguage);
  prefs.putString("tts_voice", audioSettings.ttsVoice);
  prefs.putString("audplayer", audioSettings.defaultPlayer);
  String ids;
  for (const String& id : presenceSettings.entities)
    if (id.length()) ids += (ids.length() ? "," : "") + id;
  prefs.putString("pent", ids);
  prefs.end();
  finishPortableSave();
}

bool factoryResetSettings() {
  // Every NVS namespace the firmware writes: settings, HA link, deck UI and MQTT.
  static const char* const kSpaces[] = {NVS_NAMESPACE, NVS_NAMESPACE_LEGACY,
    "deckpc", "deckha", "deckui", "deckmqtt", "officebambu", "tactula-auth"};
  bool ok = true;
  for (const char* ns : kSpaces) {
    if (!prefs.begin(ns, false)) {
      ok = false;
      continue;
    }
    ok &= prefs.clear();
    prefs.end();
  }
  return ok;
}

// ---------------------------------------------------------------------------
//  Hostname sanitizer
// ---------------------------------------------------------------------------
void sanitizeHostname(const char* in, char* out, size_t outSize) {
  if (!outSize) return;
  // Work in a temporary string so in and out are allowed to overlap.
  String clean;
  clean.reserve(outSize);
  bool lastHyphen = false;
  for (size_t i = 0; in && in[i]; ++i) {
    char ch = in[i];
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
      clean += ch;
      lastHyphen = false;
    } else if ((ch == '-' || ch == ' ' || ch == '_') && clean.length() && !lastHyphen) {
      clean += '-';
      lastHyphen = true;
    }
  }
  while (clean.endsWith("-")) clean.remove(clean.length() - 1);
  // Public product identity is tactula; NVS namespace remains touchdeck.
  // Preserve suffixes from old touchdeck-* hostnames across OTA updates.
  if (clean == "touchdeck") clean = "tactula";
  else if (clean.startsWith("touchdeck-"))
    clean = String("tactula-") + clean.substring(strlen("touchdeck-"));
  else if (!clean.startsWith("tactula"))
    clean = clean.length() ? String("tactula-") + clean : String("tactula");
  // Bare product names and generated hexadecimal names are reserved defaults.
  // This also regenerates the default when restoring a backup to another unit.
  bool generated = clean.startsWith("tactula-") && (clean.length() == 12 || clean.length() == 14);
  for (size_t i = 8; generated && i < clean.length(); ++i) {
    const char c = clean[i];
    generated = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  }
  if (clean == "tactula" || generated) {
    char suffix[7];
    deviceIdentitySuffix(suffix);
    clean = String("tactula-") + suffix;
  }
  clean.toCharArray(out, outSize);
  size_t n = strlen(out);
  while (n && out[n - 1] == '-') out[--n] = '\0';
  if (!n) strlcpy(out, "tactula", outSize);
}
