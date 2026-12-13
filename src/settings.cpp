#include "debug_log.h"
#include "tactula_settings.h"
#include "deck_date_format.h"
#include "config.h"
#include "led.h"       // sanitizeLedPin()
#include "haptic.h"    // sanitizeHapticPin()
#include <Preferences.h>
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
  defaultDisplaySettings(dispSettings);
  defaultNetworkSettings(netSettings);
  defaultBacklightSettings(backlightSettings);
  defaultLedSettings(ledSettings);

  prefs.begin(s_settingsNamespace, false);
  if (!prefs.isKey("rot")) {
    migrateFromStatNode();
  } else {
    dispSettings.rotation = prefs.getUChar("rot", dispSettings.rotation) & 3;
    dispSettings.tempScaleMax = prefs.getUShort("tscale", dispSettings.tempScaleMax);
    dispSettings.powerScaleW = prefs.getUShort("pscale", dispSettings.powerScaleW);
    dispSettings.warnThresholdPct = prefs.getUChar("warnpct", dispSettings.warnThresholdPct);
  }
  dispSettings.theme = normalizeDisplayTheme(prefs.getUChar("theme", dispSettings.theme));
  dispSettings.tactulaRadius = min<uint8_t>(prefs.getUChar("tacradius", dispSettings.tactulaRadius), TACTULA_RADIUS_MAX);
  dispSettings.tactulaPadding = min<uint8_t>(prefs.getUChar("tacpadding", dispSettings.tactulaPadding), TACTULA_PADDING_MAX);
  dispSettings.glassTint = min<uint8_t>(prefs.getUChar("gtint", dispSettings.glassTint), 100);
  dispSettings.glassBlur = min<uint8_t>(prefs.getUChar("gblur", dispSettings.glassBlur), 24);
  dispSettings.glassDim = min<uint8_t>(prefs.getUChar("gdim", dispSettings.glassDim), 100);
  dispSettings.glassOn = constrain(prefs.getUChar("gon", dispSettings.glassOn), 20, 100);
  dispSettings.wallEvery = prefs.getUChar("wevery", 5);
  if (!validWallEvery(dispSettings.wallEvery)) dispSettings.wallEvery = 5;
  dispSettings.wallOrder = min<uint8_t>(prefs.getUChar("worder", 0), 1);
  dispSettings.wallSource = prefs.isKey("wsrc") ? min<uint8_t>(prefs.getUChar("wsrc", 0), WALL_SOURCE_FEED)
                                               : prefs.getBool("wdaily", false) ? 1 : 0;
  dispSettings.dailyMirror = min<uint8_t>(prefs.getUChar("dsource", prefs.getBool("dmirror", false) ? 1 : 0), 2);
  normalizeWallpaperSource(dispSettings);
  dailyFeedId = prefs.getString("dfeedid", "");
  dailyFeedBase = prefs.getString("dfeedbase", DEFAULT_DAILY_FEED_BASE);
  if (!normalizeDailyFeedBase(dailyFeedBase)) {
    // An invalid stored address must not send a private key to the default host.
    dailyFeedId = "";
    dailyFeedBase = DEFAULT_DAILY_FEED_BASE;
  }
  dispSettings.sdCard = prefs.getBool("sdon", false);
  dispSettings.dailyMax = prefs.getUShort("dmax", 100);
  if (!validDailyMax(dispSettings.dailyMax)) dispSettings.dailyMax = 100;
  dispSettings.dailyHour = min<uint8_t>(prefs.getUChar("dhour", 3), 23);
  dispSettings.dailyOrient = min<uint8_t>(prefs.getUChar("dorient", 0), 2);
  dispSettings.dailyCount = constrain(prefs.getUChar("dcount", 12), 1, DAILY_MAX_COUNT);
  dispSettings.glassAutoText = prefs.getBool("gauto", false);
  dispSettings.smoothCharts = prefs.getBool("smooth", true);
  dispSettings.tileFx = min<uint8_t>(prefs.getUChar("tilefx", 0), 5);
  dispSettings.fxTouch = min<uint8_t>(prefs.getUChar("fxtouch", 0), 4);
  dispSettings.fxToggle = min<uint8_t>(prefs.getUChar("fxtoggle", 0), 4);
  dispSettings.fxPage = min<uint8_t>(prefs.getUChar("fxpage", 0), 4);
  dispSettings.fxCard = min<uint8_t>(prefs.getUChar("fxcard", 0), 3);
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
  brightness = prefs.getUChar("bright", 200);
  manualNightSetting = prefs.getBool("manualnight", false);
  nightOverrideUntil = prefs.getUInt("nightoverride", 0);
  manualDisplayOffSetting = prefs.getBool("manualoff", false);
  presenceSettings.sleepMin = min<uint16_t>(prefs.getUShort("psleep", 0), 1440);
  presenceSettings.dimPct = min<uint8_t>(prefs.getUChar("pdim", 0), 100);
  presenceSettings.frame = prefs.getBool("pframe", false);
  presenceSettings.frameEvery = prefs.getUChar("pfevery", 5);
  if (!validFrameEvery(presenceSettings.frameEvery)) presenceSettings.frameEvery = 5;
  presenceSettings.frameClock = prefs.getBool("pfclock", true);
  presenceSettings.frameClockLarge = prefs.getBool("pfclocklarge", false);
  presenceSettings.frameWeatherIcon = prefs.getBool("pfweathericon", true);
  presenceSettings.frameWeatherEntity = prefs.getString("pfweatherent", "");
  if (!presenceSettings.frameWeatherEntity.startsWith("weather.") || presenceSettings.frameWeatherEntity.length() > 80)
    presenceSettings.frameWeatherEntity = "";
  presenceSettings.frameWeatherTemperature = min<uint8_t>(prefs.getUChar("pfweathertemp", 0), 2);
  presenceSettings.frameClockBackground = prefs.getBool("pfclockbg", true);
  presenceSettings.frameAnim = prefs.getBool("pfanim", true);
  presenceSettings.frameClockMove = prefs.getBool("pfclockmove", true);
  presenceSettings.mediaKeepAwake = prefs.getBool("mediaawake", false);
  presenceSettings.notifyEnabled = prefs.getBool("nt_enabled", true);
  presenceSettings.notifyPersistent = prefs.getBool("nt_persist", false);
  presenceSettings.notifySeconds = constrain(prefs.getUShort("nt_seconds", 6), 3, 120);
  presenceSettings.notifyWake = prefs.getBool("nt_wake", true);
  presenceSettings.notifyQuiet = prefs.getBool("nt_quiet", true);
  presenceSettings.notifySound = prefs.getBool("nt_sound", false);
  presenceSettings.notifySpeechMode = min<uint8_t>(prefs.getUChar("nt_speech", 0), 2);
  presenceSettings.notifySpeakTitle = prefs.getBool("nt_title", false);
  presenceSettings.notifyStyle = min<uint8_t>(prefs.getUChar("nt_style", 0), 3);
  presenceSettings.timerLocal = prefs.getBool("tm_local", true);
  presenceSettings.timerLocalFile = prefs.getString("tm_local_file", "");
  presenceSettings.timerRemote = prefs.getBool("tm_remote", false);
  presenceSettings.timerRepeat = prefs.getBool("tm_repeat", false);
  presenceSettings.timerDurationMs = prefs.getUInt("tm_dur_ms", 0);
  presenceSettings.timerQuiet = prefs.getBool("tm_quiet", false);
  presenceSettings.timerPlayer = prefs.getString("tm_player", "");
  presenceSettings.timerMedia = prefs.getString("tm_media", "");
  presenceSettings.notifyLocal = prefs.getBool("nt_local", presenceSettings.timerLocal);
  presenceSettings.notifyRemote = prefs.getBool("nt_remote", presenceSettings.timerRemote);
  presenceSettings.notifyLocalFile = prefs.getString("nt_file", presenceSettings.timerLocalFile);
  presenceSettings.notifyPlayer = prefs.getString("nt_player", presenceSettings.timerPlayer);
  presenceSettings.notifyMedia = prefs.getString("nt_media", presenceSettings.timerMedia);
  presenceSettings.nightWake = prefs.getBool("pnwake", false);
  presenceSettings.nightWakeLevel = prefs.getUChar("pnwlvl", 128);
  hapticSettings.enabled = prefs.getBool("hapon", false);
  hapticSettings.pin = prefs.getUChar("happin", 0);
  hapticSettings.strength = constrain(prefs.getUChar("hapstr", 100), HAPTIC_MIN_STRENGTH, 100);
  hapticSettings.pulseMs = constrain(prefs.getUChar("hapms", 40), HAPTIC_MIN_MS, HAPTIC_MAX_MS);
  audioSettings.enabled = prefs.getBool("audon", false);
  audioSettings.volume = min<uint8_t>(prefs.getUChar("audvol", 70), 100);
  audioSettings.nightMute = prefs.getBool("audnight", true);
  audioSettings.click = prefs.getBool("audclk", false);
  audioSettings.remoteEnabled = prefs.getBool("audremote", true);
  audioSettings.ttsEnabled = prefs.getBool("tts_on", false);
  audioSettings.ttsCache = prefs.getBool("tts_cache", true);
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
  prefs.putUChar("rot", dispSettings.rotation);
  prefs.putUShort("tscale", dispSettings.tempScaleMax);
  prefs.putUShort("pscale", dispSettings.powerScaleW);
  prefs.putUChar("warnpct", dispSettings.warnThresholdPct);
  prefs.putUChar("theme", dispSettings.theme);
  prefs.putUChar("tacradius", dispSettings.tactulaRadius);
  prefs.putUChar("tacpadding", dispSettings.tactulaPadding);
  prefs.putUChar("gtint", dispSettings.glassTint);
  prefs.putUChar("gblur", dispSettings.glassBlur);
  prefs.putUChar("gdim", dispSettings.glassDim);
  prefs.putUChar("gon", dispSettings.glassOn);
  prefs.putUChar("wevery", dispSettings.wallEvery);
  prefs.putUChar("worder", dispSettings.wallOrder);
  prefs.putBool("wdaily", dispSettings.wallSource != 0);
  prefs.putUChar("wsrc", dispSettings.wallSource);
  prefs.putBool("dmirror", dispSettings.dailyMirror == 1);
  prefs.putUChar("dsource", dispSettings.dailyMirror);
  prefs.putString("dfeedid", dailyFeedId);
  prefs.putString("dfeedbase", dailyFeedBase);
  prefs.putBool("sdon", dispSettings.sdCard);
  prefs.putUShort("dmax", dispSettings.dailyMax);
  prefs.putUChar("dhour", dispSettings.dailyHour);
  prefs.putUChar("dorient", dispSettings.dailyOrient);
  prefs.putUChar("dcount", dispSettings.dailyCount);
  prefs.putBool("gauto", dispSettings.glassAutoText);
  prefs.putBool("smooth", dispSettings.smoothCharts);
  prefs.putUChar("tilefx", dispSettings.tileFx);
  prefs.putUChar("fxtouch", dispSettings.fxTouch);
  prefs.putUChar("fxtoggle", dispSettings.fxToggle);
  prefs.putUChar("fxpage", dispSettings.fxPage);
  prefs.putUChar("fxcard", dispSettings.fxCard);
  prefs.putBytes("net", &netSettings, sizeof(NetworkSettings));
  prefs.putBytes("backlight", &backlightSettings, sizeof(BacklightSettings));
  prefs.putBytes("led", &ledSettings, sizeof(LedSettings));
  prefs.putString("ssid", wifiSSID);
  prefs.putString("pass", wifiPass);
  prefs.putUChar("bright", brightness);
  prefs.putUShort("psleep", presenceSettings.sleepMin);
  prefs.putUChar("pdim", presenceSettings.dimPct);
  prefs.putBool("pframe", presenceSettings.frame);
  prefs.putUChar("pfevery", presenceSettings.frameEvery);
  prefs.putBool("pfclock", presenceSettings.frameClock);
  prefs.putBool("pfclocklarge", presenceSettings.frameClockLarge);
  prefs.putBool("pfweathericon", presenceSettings.frameWeatherIcon);
  prefs.putString("pfweatherent", presenceSettings.frameWeatherEntity);
  prefs.putUChar("pfweathertemp", presenceSettings.frameWeatherTemperature);
  prefs.putBool("pfclockbg", presenceSettings.frameClockBackground);
  prefs.putBool("pfanim", presenceSettings.frameAnim);
  prefs.putBool("pfclockmove", presenceSettings.frameClockMove);
  prefs.putBool("mediaawake", presenceSettings.mediaKeepAwake);
  prefs.putBool("nt_enabled", presenceSettings.notifyEnabled);
  prefs.putBool("nt_persist", presenceSettings.notifyPersistent);
  prefs.putUShort("nt_seconds", presenceSettings.notifySeconds);
  prefs.putBool("nt_wake", presenceSettings.notifyWake);
  prefs.putBool("nt_quiet", presenceSettings.notifyQuiet);
  prefs.putBool("nt_sound", presenceSettings.notifySound);
  prefs.putUChar("nt_speech", presenceSettings.notifySpeechMode);
  prefs.putBool("nt_title", presenceSettings.notifySpeakTitle);
  prefs.putUChar("nt_style", presenceSettings.notifyStyle);
  prefs.putBool("nt_local", presenceSettings.notifyLocal);
  prefs.putBool("nt_remote", presenceSettings.notifyRemote);
  prefs.putString("nt_file", presenceSettings.notifyLocalFile);
  prefs.putString("nt_player", presenceSettings.notifyPlayer);
  prefs.putString("nt_media", presenceSettings.notifyMedia);
  prefs.putBool("tm_local", presenceSettings.timerLocal);
  prefs.putString("tm_local_file", presenceSettings.timerLocalFile);
  prefs.putBool("tm_remote", presenceSettings.timerRemote);
  prefs.putBool("tm_repeat", presenceSettings.timerRepeat);
  prefs.putUInt("tm_dur_ms", presenceSettings.timerDurationMs);
  prefs.putBool("tm_quiet", presenceSettings.timerQuiet);
  prefs.putString("tm_player", presenceSettings.timerPlayer);
  prefs.putString("tm_media", presenceSettings.timerMedia);
  prefs.putBool("pnwake", presenceSettings.nightWake);
  prefs.putUChar("pnwlvl", presenceSettings.nightWakeLevel);
  prefs.putBool("hapon", hapticSettings.enabled);
  prefs.putUChar("happin", hapticSettings.pin);
  prefs.putUChar("hapstr", hapticSettings.strength);
  prefs.putUChar("hapms", hapticSettings.pulseMs);
  prefs.putBool("audon", audioSettings.enabled);
  prefs.putUChar("audvol", audioSettings.volume);
  prefs.putBool("audnight", audioSettings.nightMute);
  prefs.putBool("audclk", audioSettings.click);
  prefs.putBool("audremote", audioSettings.remoteEnabled);
  prefs.putBool("tts_on", audioSettings.ttsEnabled);
  prefs.putBool("tts_cache", audioSettings.ttsCache);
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
