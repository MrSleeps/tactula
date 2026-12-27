#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
#include "deck_modules.h"
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
#include "deck_native.h"
#include "deck_extensions.h"
#endif
#endif
#if defined(BOARD_IS_JC8012P4A1C)
#include "p4_board.h"
#endif
// TouchDeck web portal, JSON APIs, live screen capture, OTA update, and
// captive-portal redirects. Static UI assets are streamed from PROGMEM in
// bounded chunks so the full page is never assembled in heap.
#include "debug_log.h"
#include "runtime_diagnostics.h"
#include "web_server.h"
#include "tactula_settings.h"
#include "deck_date_format.h"
#include "deck_auth.h"
#include "wifi_manager.h"
#include "display_ui.h"
#include "led.h"
#include "haptic.h"
#include "audio.h"
#include "agent.h"
#include "wake_word.h"
#include "config.h"
#include "web_assets.h"
#include "deck_ui.h"
#include "p4_trace.h"
#include "deck_config.h"
#include "deck_ha.h"
#include "deck_http.h"
#include "deck_mqtt.h"
#include "deck_companion_crypto.h"
#include <HTTPClient.h>
#include "deck_icons.h"
#include "deck_wall.h"
#include "deck_sd.h"
#include "deck_icon_storage.h"
#include "deck_daily.h"
#include "deck_updates.h"
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
#include "deck_office_bambu.h"
#include "deck_bambu_ha.h"
#endif
#include "deck_sys.h"
#include "psram_json.h"
#include "crash_log.h"
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B) && defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
#include "deck_extension_verify.h"
#endif
#include <LittleFS.h>
#include <Preferences.h>
#include <nvs.h>
#include <esp_err.h>
#include "web_pool.h"
#include <errno.h>
#include <dirent.h>
#include <sys/stat.h>
#include <ArduinoJson.h>
#include <Update.h>
#include <esp_task_wdt.h>
#include <esp_heap_caps.h>
#include "esp_ota_ops.h"
#include "esp_app_format.h"
#include "firmware_board_guard.h"
#include "ota_flash_guard.h"
#include <WiFi.h>
#include <time.h>
#include <algorithm>
#include <new>
#include <JPEGENC.h>
#include <freertos/queue.h>
#include <freertos/task.h>

static PooledWebServer server(80);

// Deferred restart (so the HTTP response flushes before reboot).
static unsigned long restartAt = 0;
static bool eraseWifiAtRestart = false;
static void scheduleRestart(unsigned long delayMs, bool eraseWifi = false) {
  restartAt = millis() + delayMs;
  eraseWifiAtRestart = eraseWifi;
}

// OTA state.
static bool   otaInProgress = false;
static bool   otaFirstChunk = true;
static uint8_t otaImageHeader[firmwareBoard::prefixSize] = {};
static size_t otaImageHeaderBytes = 0;
static String otaError = "";


// ---------------------------------------------------------------------------
//  Portal assets and JSON helpers
// ---------------------------------------------------------------------------
static bool writeClientAll(WiFiClient& client, const uint8_t* data, size_t len,
                           uint32_t stallMs = 500, uint32_t deadlineMs = 1500,
                           size_t* bytesWritten = nullptr) {
  if (bytesWritten) *bytesWritten = 0;
  p4Trace::HttpScope trace(p4Trace::HttpPhase::Write);
  // A 100 ms absolute deadline truncated valid responses on congested
  // Wi-Fi. Allow short TCP backpressure, but bound each chunk so a stalled
  // browser cannot monopolise the UI task indefinitely.
  const int fd = client.fd();
  if (fd < 0) return false;
  const uint32_t started = millis();
  uint32_t lastProgress = started;
  const size_t requested = len;
  unsigned partialWrites = 0, retries = 0;
  int lastError = 0;
  while (len > 0) {
#if defined(BOARD_IS_JC8012P4A1C)
    const size_t attempt = len;
#else
    // Avoid repeatedly splitting a preview row at the TCP segment boundary.
    const size_t attempt = min(len, (size_t)1024);
#endif
    const int sent = lwip_send(fd, data, attempt, MSG_DONTWAIT);
    lastError = sent < 0 ? errno : 0;
    if (sent > 0) {
      if ((size_t)sent < attempt) ++partialWrites;
      data += sent;
      len -= sent;
      if (bytesWritten) *bytesWritten += (size_t)sent;
      lastProgress = millis();
    } else if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR && errno != ENOBUFS && errno != ENOMEM) {
      debugSerial.printf("HTTP write failed: errno=%d, remaining=%u/%u\n", errno, (unsigned)len, (unsigned)requested);
      return false;
    } else {
      ++retries;
      esp_task_wdt_reset();
      delay(1);
    }
    const uint32_t now = millis();
    if (len && (now - lastProgress >= stallMs || now - started >= deadlineMs)) {
      debugSerial.printf("HTTP write stalled: remaining=%u/%u, elapsed=%lu ms, idle=%lu ms, errno=%d, partial=%u, retries=%u\n",
                         (unsigned)len, (unsigned)requested, (unsigned long)(now - started),
                         (unsigned long)(now - lastProgress), lastError, partialWrites, retries);
      return false;
    }
  }
  return true;
}

static void streamAsset(const void* data, size_t len, const char* contentType,
                        const char* cacheControl, bool gzipped = false) {
  static const size_t CHUNK_SIZE = 2048;
  uint8_t* chunk = (uint8_t*)malloc(CHUNK_SIZE);
  if (!chunk) {
    server.send(503, "text/plain", "Out of memory");
    return;
  }

  server.sendHeader("Cache-Control", cacheControl);
  if (gzipped) server.sendHeader("Content-Encoding", "gzip");
  server.setContentLength(len);
  server.send(200, contentType, "");
  WiFiClient client = server.client();
#if !defined(BOARD_IS_JC8012P4A1C)
  client.setNoDelay(true);
#endif

  // Portal HTML and JS are larger than a preview row; allow TCP to recover
  // from transient Wi-Fi stalls without cutting a valid response short.
  // Keep both a per-chunk and an overall deadline.
  const uint32_t started = millis();
  size_t offset = 0;
  while (offset < len && millis() - started < 20000) {
    const size_t count = min(CHUNK_SIZE, len - offset);
    memcpy_P(chunk, (const uint8_t*)data + offset, count);
    if (!writeClientAll(client, chunk, count, 3000, 5000)) break;
    offset += count;
    esp_task_wdt_reset();
    delay(0);
  }
  free(chunk);
  if (offset != len) {
    debugSerial.printf("HTTP asset transfer incomplete (%s, %u/%u bytes in %lu ms)\n",
                       contentType, (unsigned)offset, (unsigned)len,
                       (unsigned long)(millis() - started));
    client.stop();
  }
}

static void handleRoot() {
  streamAsset(WEB_INDEX_HTML, sizeof(WEB_INDEX_HTML), "text/html",
              "no-cache, no-store, must-revalidate", true);
}

static void handleTactulaMark() {
  streamAsset(WEB_TACTULA_MARK_SVG, sizeof(WEB_TACTULA_MARK_SVG), "image/svg+xml",
              "public, max-age=31536000, immutable", true);
}

static void handlePortalCss() {
  streamAsset(WEB_PORTAL_CSS, sizeof(WEB_PORTAL_CSS), "text/css",
              "public, max-age=31536000, immutable", true);
}

static void handlePortalLayoutCss() {
  streamAsset(WEB_PORTAL_LAYOUT_CSS, sizeof(WEB_PORTAL_LAYOUT_CSS), "text/css",
              "public, max-age=31536000, immutable", true);
}

static void handlePortalJs() {
  streamAsset(WEB_PORTAL_JS, sizeof(WEB_PORTAL_JS), "application/javascript",
              "public, max-age=31536000, immutable", true);
}

static void sendJsonMessage(int status, bool ok, const char* message,
                            bool restarting = false) {
  JsonDocument doc;
  doc["success"] = ok;
  doc["message"] = message;
  if (restarting) doc["restarting"] = true;
  String out;
  serializeJson(doc, out);
  server.send(status, "application/json", out);
}


static long clampedArg(const char* name, long current, long minValue, long maxValue) {
  if (!server.hasArg(name)) return current;
  long value = server.arg(name).toInt();
  if (value < minValue) value = minValue;
  if (value > maxValue) value = maxValue;
  return value;
}

static void formatMinuteOfDay(uint16_t minute, char* out, size_t outSize) {
  snprintf(out, outSize, "%02u:%02u", minute / 60, minute % 60);
}

static uint16_t minuteOfDayArg(const char* name, uint16_t current) {
  if (!server.hasArg(name)) return current;
  int hour = -1, minute = -1;
  if (sscanf(server.arg(name).c_str(), "%d:%d", &hour, &minute) != 2)
    return current;
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59) return current;
  return (uint16_t)(hour * 60 + minute);
}

static void presenceJson(JsonObject out) {
  out["sleep"] = presenceSettings.sleepMin;
  out["dim"] = presenceSettings.dimPct;
  out["frame"] = presenceSettings.frame;
  out["frameEvery"] = presenceSettings.frameEvery;
  out["frameClock"] = presenceSettings.frameClock;
  out["frameClockLarge"] = presenceSettings.frameClockLarge;
  out["frameWeatherIcon"] = presenceSettings.frameWeatherIcon;
  out["frameWeatherEntity"] = presenceSettings.frameWeatherEntity;
  out["frameWeatherTemperature"] = presenceSettings.frameWeatherTemperature;
  out["frameClockBackground"] = presenceSettings.frameClockBackground;
  out["frameAnim"] = presenceSettings.frameAnim;
  out["frameClockMove"] = presenceSettings.frameClockMove;
  out["mediaKeepAwake"] = presenceSettings.mediaKeepAwake;
  out["notifyEnabled"] = presenceSettings.notifyEnabled;
  out["notifyPersistent"] = presenceSettings.notifyPersistent;
  out["notifySeconds"] = presenceSettings.notifySeconds;
  out["notifyWake"] = presenceSettings.notifyWake;
  out["notifyQuiet"] = presenceSettings.notifyQuiet;
  out["notifySound"] = presenceSettings.notifySound;
  out["notifySpeechMode"] = presenceSettings.notifySpeechMode;
  out["notifySpeakTitle"] = presenceSettings.notifySpeakTitle;
  out["notifyStyle"] = presenceSettings.notifyStyle;
  out["notifyLocal"] = presenceSettings.notifyLocal;
  out["notifyRemote"] = presenceSettings.notifyRemote;
  out["notifyLocalFile"] = presenceSettings.notifyLocalFile;
  out["notifyPlayer"] = presenceSettings.notifyPlayer;
  out["notifyMedia"] = presenceSettings.notifyMedia;
  out["timerLocal"] = presenceSettings.timerLocal;
  out["timerLocalFile"] = presenceSettings.timerLocalFile;
  out["timerRemote"] = presenceSettings.timerRemote;
  out["timerRepeat"] = presenceSettings.timerRepeat;
  out["timerDurationMs"] = presenceSettings.timerDurationMs;
  out["timerQuiet"] = presenceSettings.timerQuiet;
  out["timerPlayer"] = presenceSettings.timerPlayer;
  out["timerMedia"] = presenceSettings.timerMedia;
  out["nightWake"] = presenceSettings.nightWake;
  out["nightWakeLevel"] = presenceSettings.nightWakeLevel;
  JsonArray ids = out["entities"].to<JsonArray>();
  for (const String& id : presenceSettings.entities)
    if (id.length()) ids.add(id);
}

// Speaker settings, in /api/config and the backup.
static void audioSettingsJson(JsonObject o) {
  o["enabled"] = audioSettings.enabled;
  o["volume"] = audioSettings.volume;
  o["nightMute"] = audioSettings.nightMute;
  o["click"] = audioSettings.click;
  o["remoteEnabled"] = audioSettings.remoteEnabled;
  o["remoteAnnounce"] = audioSettings.remoteAnnounce;
  o["defaultPlayer"] = audioSettings.defaultPlayer;
  o["ttsEnabled"] = audioSettings.ttsEnabled;
  o["ttsCache"] = audioSettings.ttsCache;
  o["ttsProvider"] = audioSettings.ttsProvider;
  o["ttsPlayer"] = audioSettings.ttsPlayer;
  o["ttsLanguage"] = audioSettings.ttsLanguage;
  o["ttsVoice"] = audioSettings.ttsVoice;
}

// An HA entity id as typed into the portal: domain.object, lowercase letters, digits, '_'.
static bool validEntityId(const String& id) {
  const int dot = id.indexOf('.');
  if (id.length() > 80 || dot <= 0 || dot == (int)id.length() - 1 || id.indexOf('.', dot + 1) >= 0) return false;
  for (size_t i = 0; i < id.length(); i++) {
    const char c = id[i];
    if (c != '.' && c != '_' && !isDigit(c) && !(c >= 'a' && c <= 'z')) return false;
  }
  return true;
}

static bool validAudioPlayer(const String& player) {
  return !player.length() || (player.startsWith("media_player.") && validEntityId(player));
}

static bool validTtsSettings(const AudioSettings& a) {
  if (a.ttsProvider.length() && (!a.ttsProvider.startsWith("tts.") || !validEntityId(a.ttsProvider))) return false;
  if (!validAudioPlayer(a.ttsPlayer) || a.ttsLanguage.length() > 24) return false;
  for (char ch : a.ttsLanguage) if (!(isalnum((unsigned char)ch) || ch=='-' || ch=='_')) return false;
  if (a.ttsVoice.length() > 128) return false;
  for (size_t i = 0; i < a.ttsVoice.length(); ++i)
    if ((uint8_t)a.ttsVoice[i] < 32 || a.ttsVoice[i] == 127) return false;
  return !a.ttsEnabled || (a.ttsProvider.length() && (a.ttsPlayer.length() || a.defaultPlayer.length()));
}

static bool validNotificationOutput(const PresenceSettings& p, const AudioSettings& audio = audioSettings) {
  if (p.notifyLocalFile.length() && !audioValidName(p.notifyLocalFile)) return false;
  if (p.notifyPlayer.length() && (!p.notifyPlayer.startsWith("media_player.") || !validEntityId(p.notifyPlayer))) return false;
  if (p.notifyMedia.length() > 512) return false;
  if (p.notifyMedia.length() && !audioRemoteName(p.notifyMedia) && !p.notifyMedia.startsWith("media-source://") &&
      !p.notifyMedia.startsWith("http://") && !p.notifyMedia.startsWith("https://")) return false;
  for (size_t k=0; k<p.notifyMedia.length(); ++k)
    if ((uint8_t)p.notifyMedia[k] < 32 || p.notifyMedia[k] == 127) return false;
  return !p.notifyRemote || ((p.notifyPlayer.length() || audio.defaultPlayer.length()) && p.notifyMedia.length());
}

static bool validTimerOutput(const PresenceSettings& p, const AudioSettings& audio = audioSettings) {
  if (p.timerLocalFile.length() && !audioValidName(p.timerLocalFile)) return false;
  if (p.timerPlayer.length() &&
      (!p.timerPlayer.startsWith("media_player.") || !validEntityId(p.timerPlayer))) return false;
  if (p.timerMedia.length() > 512) return false;
  if (p.timerMedia.length() && !audioRemoteName(p.timerMedia) && !p.timerMedia.startsWith("media-source://") &&
      !p.timerMedia.startsWith("http://") && !p.timerMedia.startsWith("https://")) return false;
  for (size_t i=0; i<p.timerMedia.length(); ++i)
    if ((uint8_t)p.timerMedia[i] < 32 || p.timerMedia[i] == 127) return false;
  if (p.timerDurationMs > 10800000UL) return false;
  return !p.timerRemote || ((p.timerPlayer.length() || audio.defaultPlayer.length()) && p.timerMedia.length());
}

// Onboarding completion is device-local, not a browser cookie. Existing saved
// dashboards (even damaged ones) are never eligible for starter replacement.
static bool onboardingDismissed() {
  Preferences prefs;
  if (!prefs.begin("deckui", true)) return false;
  const bool done = prefs.getBool("setupdone", false);
  prefs.end();
  return done;
}
static bool onboardingAvailable() {
  return deck::deckConfigIsFactory() && deckBootConfigSource() == "built-in" &&
      !deckBootConfigError().length() && !onboardingDismissed();
}
static void handleOnboardingStatus() {
  JsonDocument doc;
  doc["available"] = onboardingAvailable();
  doc["has_token"] = deck::haHasToken();
  doc["url"] = deck::haUrl();
  doc["link"] = deck::haLinkName(deck::haLink());
  doc["error"] = deck::haLastError();
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}
static void handleOnboardingDismiss() {
  Preferences prefs;
  if (!prefs.begin("deckui", false)) {
    sendJsonMessage(500, false, "Could not save setup status."); return;
  }
  const bool ok = prefs.putBool("setupdone", true) == 1;
  prefs.end();
  if (!ok) { sendJsonMessage(500, false, "Could not save setup status."); return; }
  sendJsonMessage(200, true, "Setup finished.");
}
static void handleOnboardingStarter() {
  // Recheck on the firmware, not just in the browser: a concurrent editor,
  // restore or printer setup must never be overwritten by this endpoint.
  if (!onboardingAvailable()) {
    sendJsonMessage(409, false, "A dashboard already exists or setup was skipped. Use Pages & tiles."); return;
  }
  if (deck::haLink() != deck::HA_CONNECTED) {
    sendJsonMessage(409, false, "Connect Home Assistant before creating a starter dashboard."); return;
  }
  if (!server.hasArg("plain") || server.arg("plain").length() > 8192) {
    sendJsonMessage(400, false, "Invalid starter dashboard."); return;
  }
  String error;
  if (!deckApplyConfig(server.arg("plain"), error)) {
    sendJsonMessage(400, false, error.c_str()); return;
  }
  sendJsonMessage(200, true, "Starter dashboard saved.");
}

static void handleApiConfig() {
  JsonDocument doc(psramJson());
  doc["product"] = PRODUCT_NAME;
  doc["version"] = FW_VERSION;
  doc["board"] = BOARD_VARIANT;
  doc["ip"] = WiFi.localIP().toString();
  doc["deck"] = true;
  deckPageReturnJson(doc["pageReturn"].to<JsonObject>());
  doc["onboarding_available"] = onboardingAvailable();
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
  doc["bambu_available"] = true;
#else
  doc["bambu_available"] = false;
#endif

  JsonObject display = doc["display"].to<JsonObject>();
  display["rotation"] = dispSettings.rotation;
  display["brightness"] = brightness;
  display["tempScale"] = dispSettings.tempScaleMax;
  display["powerScale"] = dispSettings.powerScaleW;
  display["warnThreshold"] = dispSettings.warnThresholdPct;
  display["theme"] = dispSettings.theme;
  display["cinematicAvailable"] = CINEMATIC_THEME_AVAILABLE;
  display["tactulaRadius"] = dispSettings.tactulaRadius;
  display["tactulaPadding"] = dispSettings.tactulaPadding;
  display["glassTint"] = dispSettings.glassTint;
  display["glassBlur"] = dispSettings.glassBlur;
  display["glassDim"] = dispSettings.glassDim;
  display["wallEvery"] = dispSettings.wallEvery;
  display["wallOrder"] = dispSettings.wallOrder;
  display["wallDaily"] = dispSettings.wallSource != 0;
  display["wallSource"] = dispSettings.wallSource;
  display["dailyMirror"] = dispSettings.dailyMirror;
  display["dailyFeedBase"] = dailyFeedBase;
  display["dailyFeedId"] = dailyFeedId;
  display["sdCard"] = dispSettings.sdCard;
  display["dailyMax"] = dispSettings.dailyMax;
  display["dailyHour"] = dispSettings.dailyHour;
  display["dailyOrient"] = dispSettings.dailyOrient;
  display["dailyCount"] = dispSettings.dailyCount;
  display["glassOn"] = dispSettings.glassOn;
  display["glassAutoText"] = dispSettings.glassAutoText;
  display["smoothCharts"] = dispSettings.smoothCharts;
  display["tileFx"] = dispSettings.tileFx;
  display["fxTouch"] = dispSettings.fxTouch;
  display["fxToggle"] = dispSettings.fxToggle;
  display["fxPage"] = dispSettings.fxPage;
  display["fxCard"] = dispSettings.fxCard;

  JsonObject backlight = doc["backlight"].to<JsonObject>();
  backlight["nightEnabled"] = backlightSettings.nightEnabled != 0;
  backlight["nightBrightness"] = backlightSettings.nightBrightness;
  char timeBuf[6];
  formatMinuteOfDay(backlightSettings.nightStartMinute, timeBuf, sizeof(timeBuf));
  backlight["nightStart"] = timeBuf;
  formatMinuteOfDay(backlightSettings.nightEndMinute, timeBuf, sizeof(timeBuf));
  backlight["nightEnd"] = timeBuf;

  JsonObject led = doc["led"].to<JsonObject>();
  led["enabled"] = ledSettings.enabled != 0;
  led["pin"] = ledSettings.pin;
  led["pinValid"] = ledPinValid();
  led["brightness"] = ledSettings.brightness;
  led["nightEnabled"] = ledSettings.nightEnabled != 0;
  led["nightBrightness"] = ledSettings.nightBrightness;
  formatMinuteOfDay(ledSettings.nightStartMinute, timeBuf, sizeof(timeBuf));
  led["nightStart"] = timeBuf;
  formatMinuteOfDay(ledSettings.nightEndMinute, timeBuf, sizeof(timeBuf));
  led["nightEnd"] = timeBuf;
  led["followDisplay"] = ledSettings.followDisplay != 0;
  led["entity"] = deckLedEntity();
  mqttConfigJson(doc["mqtt"].to<JsonObject>(), true);
  presenceJson(doc["presence"].to<JsonObject>());
  JsonArray ledPins = led["allowedPins"].to<JsonArray>();
  for (uint8_t pin = 0; pin <= 48; pin++) {
    if (ledPinAllowed(pin)) ledPins.add(pin);
  }
  JsonObject haptic = doc["haptic"].to<JsonObject>();
  haptic["enabled"] = hapticSettings.enabled;
  haptic["pin"] = hapticSettings.pin;
  haptic["strength"] = hapticSettings.strength;
  haptic["pulseMs"] = hapticSettings.pulseMs;
  audioSettingsJson(doc["audio"].to<JsonObject>());

  JsonObject clock = doc["clock"].to<JsonObject>();
  clock["use24h"] = netSettings.use24h;
  clock["dateFormat"] = netSettings.dateFormat & 7;
  clock["dateOrdinal"] = bool(netSettings.dateFormat & 8);
  clock["timezone"] = netSettings.timezoneStr;
  clock["timezoneMode"] = netSettings.timezoneIndex == TZ_MODE_AUTO ? "auto" : "manual";

  JsonObject network = doc["network"].to<JsonObject>();
  network["ssid"] = wifiSSID;
  network["hostname"] = netSettings.hostname;
  network["mdns"] = netSettings.mdnsEnabled;
  network["showIp"] = netSettings.showIPAtStartup;
  network["dhcp"] = netSettings.useDHCP;
  network["staticIp"] = netSettings.staticIP;
  network["gateway"] = netSettings.gateway;
  network["subnet"] = netSettings.subnet;
  network["dns"] = netSettings.dns;

  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// ---------------------------------------------------------------------------
//  Portable configuration backup
//
//  WiFi credentials and the Home Assistant token are never included, so a
//  backup can be shared, and a restore never disconnects the device.
// ---------------------------------------------------------------------------
static const char* CONFIG_BACKUP_FORMAT = "tactula-config";
static const char* LEGACY_CONFIG_BACKUP_FORMAT = "touchdeck-config";
static const uint8_t CONFIG_BACKUP_SCHEMA = 1;
// The deck layout rides along, so this is far more than the settings alone.
static const size_t CONFIG_IMPORT_MAX_BYTES = 96u * 1024u * deck::MAX_DECK_PAGES / deck::LEGACY_DECK_PAGES;

static void handleConfigExport() {
  JsonDocument doc(psramJson());
  doc["format"] = CONFIG_BACKUP_FORMAT;
  doc["schema"] = CONFIG_BACKUP_SCHEMA;
  doc["product"] = PRODUCT_NAME;
  doc["firmware"] = FW_VERSION;
  doc["board"] = BOARD_VARIANT;
  doc["wifiCredentialsIncluded"] = false;

  JsonObject display = doc["display"].to<JsonObject>();
  display["rotation"] = dispSettings.rotation;
  display["brightness"] = brightness;
  display["tempScale"] = dispSettings.tempScaleMax;
  display["powerScale"] = dispSettings.powerScaleW;
  display["warnThreshold"] = dispSettings.warnThresholdPct;
  display["theme"] = dispSettings.theme;
  display["cinematicAvailable"] = CINEMATIC_THEME_AVAILABLE;
  display["tactulaRadius"] = dispSettings.tactulaRadius;
  display["tactulaPadding"] = dispSettings.tactulaPadding;
  display["glassTint"] = dispSettings.glassTint;
  display["glassBlur"] = dispSettings.glassBlur;
  display["glassDim"] = dispSettings.glassDim;
  display["wallEvery"] = dispSettings.wallEvery;
  display["wallOrder"] = dispSettings.wallOrder;
  display["wallDaily"] = dispSettings.wallSource != 0;
  display["wallSource"] = dispSettings.wallSource;
  display["dailyMirror"] = dispSettings.dailyMirror;
  display["dailyFeedBase"] = dailyFeedBase;
  display["sdCard"] = dispSettings.sdCard;
  display["dailyMax"] = dispSettings.dailyMax;
  display["dailyHour"] = dispSettings.dailyHour;
  display["dailyOrient"] = dispSettings.dailyOrient;
  display["dailyCount"] = dispSettings.dailyCount;
  display["glassOn"] = dispSettings.glassOn;
  display["glassAutoText"] = dispSettings.glassAutoText;
  display["smoothCharts"] = dispSettings.smoothCharts;
  display["tileFx"] = dispSettings.tileFx;
  display["fxTouch"] = dispSettings.fxTouch;
  display["fxToggle"] = dispSettings.fxToggle;
  display["fxPage"] = dispSettings.fxPage;
  display["fxCard"] = dispSettings.fxCard;

  JsonObject backlight = doc["backlight"].to<JsonObject>();
  backlight["nightEnabled"] = backlightSettings.nightEnabled != 0;
  backlight["nightBrightness"] = backlightSettings.nightBrightness;
  backlight["nightStartMinute"] = backlightSettings.nightStartMinute;
  backlight["nightEndMinute"] = backlightSettings.nightEndMinute;

  JsonObject led = doc["led"].to<JsonObject>();
  led["enabled"] = ledSettings.enabled != 0;
  led["pin"] = ledSettings.pin;
  led["brightness"] = ledSettings.brightness;
  led["nightEnabled"] = ledSettings.nightEnabled != 0;
  led["nightBrightness"] = ledSettings.nightBrightness;
  led["nightStartMinute"] = ledSettings.nightStartMinute;
  led["nightEndMinute"] = ledSettings.nightEndMinute;
  led["followDisplay"] = ledSettings.followDisplay != 0;
  JsonObject haptic = doc["haptic"].to<JsonObject>();
  haptic["enabled"] = hapticSettings.enabled;
  haptic["pin"] = hapticSettings.pin;
  haptic["strength"] = hapticSettings.strength;
  haptic["pulseMs"] = hapticSettings.pulseMs;
  audioSettingsJson(doc["audio"].to<JsonObject>());
  mqttConfigJson(doc["mqtt"].to<JsonObject>(), false);
  presenceJson(doc["presence"].to<JsonObject>());

  JsonObject clock = doc["clock"].to<JsonObject>();
  clock["use24h"] = netSettings.use24h;
  clock["dateFormat"] = netSettings.dateFormat & 7;
  clock["dateOrdinal"] = bool(netSettings.dateFormat & 8);
  clock["timezone"] = netSettings.timezoneStr;
  clock["timezoneMode"] = netSettings.timezoneIndex == TZ_MODE_AUTO ? "auto" : "manual";

  JsonObject network = doc["network"].to<JsonObject>();
  network["hostname"] = netSettings.hostname;
  network["mdns"] = netSettings.mdnsEnabled;
  network["showIp"] = netSettings.showIPAtStartup;
  network["dhcp"] = netSettings.useDHCP;
  network["staticIp"] = netSettings.staticIP;
  network["gateway"] = netSettings.gateway;
  network["subnet"] = netSettings.subnet;
  network["dns"] = netSettings.dns;

  String out;
  serializeJson(doc, out);
  // deckConfigText() returns validated JSON, so splice it in as text: a parsed
  // copy of a large deck emptied the internal heap and WiFi aborted.
  String deckText;
  deck::deckConfigText(deckText);
  out.remove(out.length() - 1);
  out.reserve(out.length() + deckText.length() + 48);
  out += ",\"deck\":{\"header\":";
  out += deckHeaderVisible() ? "true" : "false";
  out += ",\"config\":";
  out += deckText;
  out += "}}";
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("Content-Disposition",
                    "attachment; filename=tactula-config.json");
  server.send(200, "application/json", out);
}

static bool validIp(const String& value, bool allowEmpty = false) {
  if (allowEmpty && value.length() == 0) return true;
  IPAddress parsed;
  return parsed.fromString(value);
}

static bool backupFieldError(String& error, const char* path,
                             const char* expectation) {
  error = "Invalid backup field '";
  error += path;
  error += "': ";
  error += expectation;
  return false;
}

static bool readBackupInteger(JsonObjectConst object, const char* key,
                              long minValue, long maxValue, long& out,
                              String& error, const char* path) {
  JsonVariantConst value = object[key];
  if (value.isNull() || !value.is<long>())
    return backupFieldError(error, path, "expected an integer");
  const long parsed = value.as<long>();
  if (parsed < minValue || parsed > maxValue)
    return backupFieldError(error, path, "value is out of range");
  out = parsed;
  return true;
}

static bool readBackupBool(JsonObjectConst object, const char* key, bool& out,
                           String& error, const char* path) {
  JsonVariantConst value = object[key];
  if (value.isNull() || !value.is<bool>())
    return backupFieldError(error, path, "expected true or false");
  out = value.as<bool>();
  return true;
}

static bool readBackupString(JsonObjectConst object, const char* key,
                             size_t maxLength, const char*& out,
                             String& error, const char* path) {
  JsonVariantConst value = object[key];
  if (value.isNull() || !value.is<const char*>())
    return backupFieldError(error, path, "expected text");
  out = value.as<const char*>();
  if (!out || strlen(out) > maxLength)
    return backupFieldError(error, path, "text is too long");
  return true;
}

static void handleConfigImport() {
  const String& body = server.arg("plain");
  if (body.length() == 0) {
    sendJsonMessage(400, false, "Choose a tactula backup file.");
    return;
  }
  if (body.length() > CONFIG_IMPORT_MAX_BYTES) {
    sendJsonMessage(413, false, "The configuration backup is too large.");
    return;
  }

  JsonDocument doc(psramJson());
  if (deserializeJson(doc, body)) {
    sendJsonMessage(400, false, "The selected file is not valid JSON.");
    return;
  }
  JsonObjectConst root = doc.as<JsonObjectConst>();
  if (root.isNull()) {
    sendJsonMessage(400, false, "The backup root must be a JSON object.");
    return;
  }

  const char* format = nullptr;
  String error;
  if (!readBackupString(root, "format", 40, format, error, "format") ||
      (strcmp(format, CONFIG_BACKUP_FORMAT) != 0 &&
       strcmp(format, LEGACY_CONFIG_BACKUP_FORMAT) != 0)) {
    sendJsonMessage(400, false, "This is not a tactula-compatible configuration backup.");
    return;
  }
  long integer = 0;
  if (!readBackupInteger(root, "schema", 1, CONFIG_BACKUP_SCHEMA, integer, error, "schema")) {
    sendJsonMessage(400, false, "This backup schema is not supported by this firmware.");
    return;
  }

  JsonObjectConst display = root["display"].as<JsonObjectConst>();
  JsonObjectConst backlight = root["backlight"].as<JsonObjectConst>();
  JsonObjectConst led = root["led"].as<JsonObjectConst>();
  JsonObjectConst clock = root["clock"].as<JsonObjectConst>();
  JsonObjectConst network = root["network"].as<JsonObjectConst>();
  JsonObjectConst deckIn = root["deck"].as<JsonObjectConst>();
  if (display.isNull() || backlight.isNull() || led.isNull() || clock.isNull() ||
      network.isNull() || deckIn.isNull()) {
    sendJsonMessage(400, false, "The backup is incomplete.");
    return;
  }

  DisplaySettings nextDisplay = dispSettings;
  String nextDailyFeedBase = DEFAULT_DAILY_FEED_BASE;
  String nextDailyFeedId;
  NetworkSettings nextNetwork = netSettings;
  BacklightSettings nextBacklight = backlightSettings;
  LedSettings nextLed = ledSettings;
  uint8_t nextBrightness = brightness;
  bool nextHeader = deckHeaderVisible();
  bool flag = false;

#define READ_INT(section, key, minValue, maxValue, target, castType) \
  do { \
    if (!readBackupInteger(section, key, minValue, maxValue, integer, error, \
                           #section "." key)) { \
      sendJsonMessage(400, false, error.c_str()); \
      return; \
    } \
    target = (castType)integer; \
  } while (0)
#define READ_BOOL(section, key, target) \
  do { \
    if (!readBackupBool(section, key, flag, error, #section "." key)) { \
      sendJsonMessage(400, false, error.c_str()); \
      return; \
    } \
    target = flag; \
  } while (0)

  READ_INT(display, "rotation", 0, 3, nextDisplay.rotation, uint8_t);
  READ_INT(display, "brightness", 0, 255, nextBrightness, uint8_t);
  READ_INT(display, "tempScale", 1, 500, nextDisplay.tempScaleMax, uint16_t);
  READ_INT(display, "powerScale", 1, 65535, nextDisplay.powerScaleW, uint16_t);
  READ_INT(display, "warnThreshold", 0, 100, nextDisplay.warnThresholdPct, uint8_t);
  if (!display["theme"].isNull()) nextDisplay.theme = normalizeDisplayTheme(display["theme"].as<int>());
  // Backups from before the Glass sliders restore them to their defaults.
  DisplaySettings displayDefaults;
  defaultDisplaySettings(displayDefaults);
  nextDisplay.tactulaRadius = displayDefaults.tactulaRadius;
  nextDisplay.tactulaPadding = displayDefaults.tactulaPadding;
  nextDisplay.glassTint = displayDefaults.glassTint;
  nextDisplay.glassBlur = displayDefaults.glassBlur;
  nextDisplay.glassDim = displayDefaults.glassDim;
  nextDisplay.wallEvery = displayDefaults.wallEvery;
  nextDisplay.wallOrder = displayDefaults.wallOrder;
  nextDisplay.wallDaily = displayDefaults.wallDaily;
  nextDisplay.wallSource = 0;
  nextDisplay.dailyMirror = displayDefaults.dailyMirror;
  nextDisplay.sdCard = false;
  nextDisplay.dailyMax = 100;
  nextDisplay.dailyHour = displayDefaults.dailyHour;
  nextDisplay.dailyOrient = displayDefaults.dailyOrient;
  nextDisplay.dailyCount = displayDefaults.dailyCount;
  nextDisplay.glassOn = displayDefaults.glassOn;
  nextDisplay.glassAutoText = displayDefaults.glassAutoText;
  nextDisplay.smoothCharts = displayDefaults.smoothCharts;
  nextDisplay.tileFx = displayDefaults.tileFx;
  nextDisplay.fxTouch = displayDefaults.fxTouch;
  nextDisplay.fxToggle = displayDefaults.fxToggle;
  nextDisplay.fxPage = displayDefaults.fxPage;
  nextDisplay.fxCard = displayDefaults.fxCard;
  if (!display["tactulaRadius"].isNull())
    READ_INT(display, "tactulaRadius", 0, TACTULA_RADIUS_MAX, nextDisplay.tactulaRadius, uint8_t);
  if (!display["tactulaPadding"].isNull())
    READ_INT(display, "tactulaPadding", 0, TACTULA_PADDING_MAX, nextDisplay.tactulaPadding, uint8_t);
  if (!display["glassTint"].isNull()) READ_INT(display, "glassTint", 0, 100, nextDisplay.glassTint, uint8_t);
  if (!display["glassBlur"].isNull()) READ_INT(display, "glassBlur", 0, 24, nextDisplay.glassBlur, uint8_t);
  if (!display["glassDim"].isNull()) READ_INT(display, "glassDim", 0, 100, nextDisplay.glassDim, uint8_t);
  if (!display["wallEvery"].isNull()) READ_INT(display, "wallEvery", 0, 60, nextDisplay.wallEvery, uint8_t);
  if (!display["wallOrder"].isNull()) READ_INT(display, "wallOrder", 0, 1, nextDisplay.wallOrder, uint8_t);
  if (!display["wallSource"].isNull()) {
    READ_INT(display, "wallSource", 0, WALL_SOURCE_FEED, nextDisplay.wallSource, uint8_t);
  } else if (!display["wallDaily"].isNull()) {
    READ_BOOL(display, "wallDaily", nextDisplay.wallDaily);
    nextDisplay.wallSource = nextDisplay.wallDaily ? 1 : 0;
  }
  if (!display["dailyMirror"].isNull()) READ_INT(display, "dailyMirror", 0, 2, nextDisplay.dailyMirror, uint8_t);
  normalizeWallpaperSource(nextDisplay);
  if (!display["dailyFeedBase"].isNull()) {
    const char* value = display["dailyFeedBase"].as<const char*>();
    nextDailyFeedBase = value;
    if (!value || !normalizeDailyFeedBase(nextDailyFeedBase)) {
      sendJsonMessage(400, false, "invalid backup dailyFeedBase");
      return;
    }
  }
  // Export omits the key. Keep the device's key only for the same server.
  if (nextDailyFeedBase == dailyFeedBase) nextDailyFeedId = dailyFeedId;
  if (!display["dailyFeedId"].isNull()) {
    const char* value = display["dailyFeedId"].as<const char*>();
    nextDailyFeedId = value;
    if (!value || (!nextDailyFeedId.isEmpty() && !validDailyFeedId(nextDailyFeedId))) {
      sendJsonMessage(400, false, "invalid backup dailyFeedId");
      return;
    }
  }
  if (!display["sdCard"].isNull()) READ_BOOL(display, "sdCard", nextDisplay.sdCard);
  if (!display["dailyMax"].isNull()) READ_INT(display, "dailyMax", 50, 500, nextDisplay.dailyMax, uint16_t);
  if (!validDailyMax(nextDisplay.dailyMax)) {
    sendJsonMessage(400, false, "invalid dailyMax");
    return;
  }
  if (!display["dailyHour"].isNull()) READ_INT(display, "dailyHour", 0, 23, nextDisplay.dailyHour, uint8_t);
  if (!display["dailyOrient"].isNull()) READ_INT(display, "dailyOrient", 0, 2, nextDisplay.dailyOrient, uint8_t);
  if (!display["dailyCount"].isNull())
    READ_INT(display, "dailyCount", 1, DAILY_MAX_COUNT, nextDisplay.dailyCount, uint8_t);
  if (!validWallEvery(nextDisplay.wallEvery)) {
    sendJsonMessage(400, false, "invalid wallEvery");
    return;
  }
  if (!display["glassOn"].isNull()) READ_INT(display, "glassOn", 20, 100, nextDisplay.glassOn, uint8_t);
  if (!display["glassAutoText"].isNull()) READ_BOOL(display, "glassAutoText", nextDisplay.glassAutoText);
  if (!display["smoothCharts"].isNull()) READ_BOOL(display, "smoothCharts", nextDisplay.smoothCharts);
  if (!display["tileFx"].isNull()) READ_INT(display, "tileFx", 0, 5, nextDisplay.tileFx, uint8_t);
  if (!display["fxTouch"].isNull()) READ_INT(display, "fxTouch", 0, 4, nextDisplay.fxTouch, uint8_t);
  if (!display["fxToggle"].isNull()) READ_INT(display, "fxToggle", 0, 4, nextDisplay.fxToggle, uint8_t);
  if (!display["fxPage"].isNull()) READ_INT(display, "fxPage", 0, 4, nextDisplay.fxPage, uint8_t);
  if (!display["fxCard"].isNull()) READ_INT(display, "fxCard", 0, 3, nextDisplay.fxCard, uint8_t);

  READ_BOOL(backlight, "nightEnabled", nextBacklight.nightEnabled);
  READ_INT(backlight, "nightBrightness", 0, 255, nextBacklight.nightBrightness, uint8_t);
  READ_INT(backlight, "nightStartMinute", 0, 1439, nextBacklight.nightStartMinute, uint16_t);
  READ_INT(backlight, "nightEndMinute", 0, 1439, nextBacklight.nightEndMinute, uint16_t);

  READ_BOOL(led, "enabled", nextLed.enabled);
  READ_INT(led, "pin", 0, 48, nextLed.pin, uint8_t);
  READ_INT(led, "brightness", 0, 255, nextLed.brightness, uint8_t);
  READ_BOOL(led, "nightEnabled", nextLed.nightEnabled);
  READ_INT(led, "nightBrightness", 0, 255, nextLed.nightBrightness, uint8_t);
  if (!led["nightStartMinute"].isNull()) {
    READ_INT(led, "nightStartMinute", 0, 1439, nextLed.nightStartMinute, uint16_t);
    READ_INT(led, "nightEndMinute", 0, 1439, nextLed.nightEndMinute, uint16_t);
  } else {
    // Older backup: the LED dimmed only inside the backlight's schedule.
    nextLed.nightStartMinute = nextBacklight.nightStartMinute;
    nextLed.nightEndMinute = nextBacklight.nightEndMinute;
    if (!nextBacklight.nightEnabled) nextLed.nightEnabled = 0;
  }
  READ_BOOL(led, "followDisplay", nextLed.followDisplay);
  const bool sdPin = nextLed.pin >= 10 && nextLed.pin <= 13;
  if (nextLed.enabled && (sdPin ? nextDisplay.sdCard : !ledPinAllowed(nextLed.pin))) {
    sendJsonMessage(400, false, "The backup uses an LED GPIO this board does not allow.");
    return;
  }

  HapticSettings nextHaptic;  // older backups: off
  JsonObjectConst haptic = root["haptic"].as<JsonObjectConst>();
  if (!haptic.isNull()) {
    READ_BOOL(haptic, "enabled", nextHaptic.enabled);
    READ_INT(haptic, "pin", 0, 48, nextHaptic.pin, uint8_t);
    READ_INT(haptic, "strength", HAPTIC_MIN_STRENGTH, 100, nextHaptic.strength, uint8_t);
    READ_INT(haptic, "pulseMs", HAPTIC_MIN_MS, HAPTIC_MAX_MS, nextHaptic.pulseMs, uint8_t);
    const bool sdPin = nextHaptic.pin >= 10 && nextHaptic.pin <= 13;
    if (nextHaptic.enabled &&
        ((sdPin ? nextDisplay.sdCard : !ledPinAllowed(nextHaptic.pin)) ||
         (nextLed.enabled && nextLed.pin == nextHaptic.pin))) {
      sendJsonMessage(400, false, "The backup uses a vibration motor GPIO this board does not allow.");
      return;
    }
  }

  READ_BOOL(clock, "use24h", nextNetwork.use24h);
  uint8_t dateStyle = nextNetwork.dateFormat & 7;
  bool dateOrdinal = nextNetwork.dateFormat & 8;
  if (!clock["dateFormat"].isNull()) READ_INT(clock, "dateFormat", 0, 5, dateStyle, uint8_t);
  if (!clock["dateOrdinal"].isNull()) READ_BOOL(clock, "dateOrdinal", dateOrdinal);
  nextNetwork.dateFormat = dateStyle | (dateOrdinal ? 8 : 0);
  const char* textValue = nullptr;
  if (!readBackupString(clock, "timezone", sizeof(nextNetwork.timezoneStr) - 1,
                        textValue, error, "clock.timezone")) {
    sendJsonMessage(400, false, error.c_str());
    return;
  }
  strlcpy(nextNetwork.timezoneStr, textValue, sizeof(nextNetwork.timezoneStr));
  nextNetwork.timezoneIndex = nextNetwork.timezoneStr[0] ? TZ_MODE_MANUAL : TZ_MODE_AUTO;
  if (clock["timezoneMode"].is<const char*>()) {
    const String mode = clock["timezoneMode"].as<const char*>();
    if (mode != "auto" && mode != "manual") {
      sendJsonMessage(400, false, "Invalid clock.timezoneMode.");
      return;
    }
    nextNetwork.timezoneIndex = mode == "auto" ? TZ_MODE_AUTO : TZ_MODE_MANUAL;
  }

  READ_BOOL(network, "mdns", nextNetwork.mdnsEnabled);
  READ_BOOL(network, "showIp", nextNetwork.showIPAtStartup);
  READ_BOOL(network, "dhcp", nextNetwork.useDHCP);
  if (!readBackupString(network, "hostname", sizeof(nextNetwork.hostname) - 1,
                        textValue, error, "network.hostname")) {
    sendJsonMessage(400, false, error.c_str());
    return;
  }
  sanitizeHostname(textValue, nextNetwork.hostname, sizeof(nextNetwork.hostname));

  const char* networkKeys[] = { "staticIp", "gateway", "subnet", "dns" };
  char* networkTargets[] = { nextNetwork.staticIP, nextNetwork.gateway,
                             nextNetwork.subnet, nextNetwork.dns };
  const size_t networkSizes[] = { sizeof(nextNetwork.staticIP), sizeof(nextNetwork.gateway),
                                  sizeof(nextNetwork.subnet), sizeof(nextNetwork.dns) };
  for (uint8_t i = 0; i < 4; i++) {
    char path[28];
    snprintf(path, sizeof(path), "network.%s", networkKeys[i]);
    if (!readBackupString(network, networkKeys[i], networkSizes[i] - 1,
                          textValue, error, path)) {
      sendJsonMessage(400, false, error.c_str());
      return;
    }
    const bool allowEmpty = nextNetwork.useDHCP || i == 3;
    if (!validIp(String(textValue), allowEmpty)) {
      sendJsonMessage(400, false,
                      "The backup contains an invalid static IPv4 configuration.");
      return;
    }
    strlcpy(networkTargets[i], textValue, networkSizes[i]);
  }

  READ_BOOL(deckIn, "header", nextHeader);
  AudioSettings nextAudio;  // older backups: speaker off
  JsonObjectConst audio = root["audio"].as<JsonObjectConst>();
  if (!audio.isNull()) {
    READ_BOOL(audio, "enabled", nextAudio.enabled);
    READ_INT(audio, "volume", 0, 100, nextAudio.volume, uint8_t);
    READ_BOOL(audio, "nightMute", nextAudio.nightMute);
    READ_BOOL(audio, "click", nextAudio.click);
    if (!audio["remoteEnabled"].isNull()) READ_BOOL(audio, "remoteEnabled", nextAudio.remoteEnabled);
    if (!audio["remoteAnnounce"].isNull()) READ_BOOL(audio, "remoteAnnounce", nextAudio.remoteAnnounce);
    if (!audio["ttsEnabled"].isNull()) READ_BOOL(audio, "ttsEnabled", nextAudio.ttsEnabled);
    if (!audio["ttsCache"].isNull()) READ_BOOL(audio, "ttsCache", nextAudio.ttsCache);
    for (const char* key : {"ttsProvider", "ttsPlayer", "ttsLanguage", "ttsVoice"}) {
      if (audio[key].isNull()) continue;
      if (!audio[key].is<const char*>()) { sendJsonMessage(400,false,"Invalid TTS setting"); return; }
      String& target = !strcmp(key,"ttsProvider") ? nextAudio.ttsProvider :
                       !strcmp(key,"ttsPlayer") ? nextAudio.ttsPlayer :
                       !strcmp(key,"ttsLanguage") ? nextAudio.ttsLanguage : nextAudio.ttsVoice;
      target = audio[key].as<const char*>(); target.trim();
    }
    if (!audio["defaultPlayer"].isNull()) {
      if (!audio["defaultPlayer"].is<const char*>()) { sendJsonMessage(400, false, "Invalid default audio player"); return; }
      nextAudio.defaultPlayer = audio["defaultPlayer"].as<const char*>(); nextAudio.defaultPlayer.trim();
      if (!validAudioPlayer(nextAudio.defaultPlayer)) { sendJsonMessage(400, false, "Invalid default audio player"); return; }
    }
    }
  PresenceSettings nextPresence;  // older backups: never sleeps
  JsonObjectConst presence = root["presence"].as<JsonObjectConst>();
  if (!presence.isNull()) {
    READ_INT(presence, "sleep", 0, 1440, nextPresence.sleepMin, uint16_t);
    READ_INT(presence, "dim", 0, 100, nextPresence.dimPct, uint8_t);
    if (!presence["frame"].isNull()) READ_BOOL(presence, "frame", nextPresence.frame);
    if (!presence["frameClock"].isNull()) READ_BOOL(presence, "frameClock", nextPresence.frameClock);
    if (!presence["frameClockLarge"].isNull()) READ_BOOL(presence, "frameClockLarge", nextPresence.frameClockLarge);
    if (!presence["frameWeatherIcon"].isNull()) READ_BOOL(presence, "frameWeatherIcon", nextPresence.frameWeatherIcon);
    if (!presence["frameWeatherEntity"].isNull()) {
      if (!presence["frameWeatherEntity"].is<const char*>()) {
        sendJsonMessage(400, false, "Invalid photo frame weather entity.");
        return;
      }
      nextPresence.frameWeatherEntity = presence["frameWeatherEntity"].as<const char*>();
      if (nextPresence.frameWeatherEntity.length() &&
          (!nextPresence.frameWeatherEntity.startsWith("weather.") || !validEntityId(nextPresence.frameWeatherEntity))) {
        sendJsonMessage(400, false, "Invalid photo frame weather entity.");
        return;
      }
    }
    if (!presence["frameWeatherTemperature"].isNull())
      READ_INT(presence, "frameWeatherTemperature", 0, 2, nextPresence.frameWeatherTemperature, uint8_t);
    if (!presence["frameClockBackground"].isNull()) READ_BOOL(presence, "frameClockBackground", nextPresence.frameClockBackground);
    if (!presence["frameAnim"].isNull()) READ_BOOL(presence, "frameAnim", nextPresence.frameAnim);
    if (!presence["frameClockMove"].isNull()) READ_BOOL(presence, "frameClockMove", nextPresence.frameClockMove);
    if (!presence["mediaKeepAwake"].isNull()) READ_BOOL(presence, "mediaKeepAwake", nextPresence.mediaKeepAwake);
    if (!presence["notifyEnabled"].isNull()) READ_BOOL(presence, "notifyEnabled", nextPresence.notifyEnabled);
    if (!presence["notifyPersistent"].isNull()) READ_BOOL(presence, "notifyPersistent", nextPresence.notifyPersistent);
    if (!presence["notifySeconds"].isNull()) READ_INT(presence, "notifySeconds", 3, 120, nextPresence.notifySeconds, uint16_t);
    if (!presence["notifyWake"].isNull()) READ_BOOL(presence, "notifyWake", nextPresence.notifyWake);
    if (!presence["notifyQuiet"].isNull()) READ_BOOL(presence, "notifyQuiet", nextPresence.notifyQuiet);
    if (!presence["notifySound"].isNull()) READ_BOOL(presence, "notifySound", nextPresence.notifySound);
    if (!presence["notifySpeechMode"].isNull()) READ_INT(presence, "notifySpeechMode", 0, 2, nextPresence.notifySpeechMode, uint8_t);
    if (!presence["notifySpeakTitle"].isNull()) READ_BOOL(presence, "notifySpeakTitle", nextPresence.notifySpeakTitle);
    if (!presence["notifyStyle"].isNull()) READ_INT(presence, "notifyStyle", 0, 3, nextPresence.notifyStyle, uint8_t);
    if (!presence["timerLocal"].isNull()) READ_BOOL(presence, "timerLocal", nextPresence.timerLocal);
    if (!presence["timerRemote"].isNull()) READ_BOOL(presence, "timerRemote", nextPresence.timerRemote);
    if (!presence["timerRepeat"].isNull()) READ_BOOL(presence, "timerRepeat", nextPresence.timerRepeat);
    if (!presence["timerDurationMs"].isNull())
      READ_INT(presence, "timerDurationMs", 0, 10800000, nextPresence.timerDurationMs, uint32_t);
    if (!presence["timerQuiet"].isNull()) READ_BOOL(presence, "timerQuiet", nextPresence.timerQuiet);
    for (const char* key : {"timerPlayer", "timerMedia", "timerLocalFile"}) {
      if (presence[key].isNull()) continue;
      if (!presence[key].is<const char*>()) {
        sendJsonMessage(400, false, "Invalid timer alarm output.");
        return;
      }
      String& target = !strcmp(key, "timerPlayer") ? nextPresence.timerPlayer :
                       !strcmp(key, "timerLocalFile") ? nextPresence.timerLocalFile : nextPresence.timerMedia;
      target = presence[key].as<const char*>();
      target.trim();
    }
    nextPresence.notifyLocal = nextPresence.timerLocal;
    nextPresence.notifyRemote = nextPresence.timerRemote;
    nextPresence.notifyLocalFile = nextPresence.timerLocalFile;
    nextPresence.notifyPlayer = nextPresence.timerPlayer;
    nextPresence.notifyMedia = nextPresence.timerMedia;
    if (!presence["notifyLocal"].isNull()) READ_BOOL(presence, "notifyLocal", nextPresence.notifyLocal);
    if (!presence["notifyRemote"].isNull()) READ_BOOL(presence, "notifyRemote", nextPresence.notifyRemote);
    for (const char* key : {"notifyLocalFile", "notifyPlayer", "notifyMedia"}) {
      if (presence[key].isNull()) continue;
      if (!presence[key].is<const char*>()) { sendJsonMessage(400, false, "Invalid notification sound"); return; }
      String& target = !strcmp(key,"notifyLocalFile") ? nextPresence.notifyLocalFile :
                       !strcmp(key,"notifyPlayer") ? nextPresence.notifyPlayer : nextPresence.notifyMedia;
      target = presence[key].as<const char*>(); target.trim();
    }
    if (audio["defaultPlayer"].isNull())
      nextAudio.defaultPlayer = nextPresence.timerPlayer.length() ? nextPresence.timerPlayer : nextPresence.notifyPlayer;
    if (!validTtsSettings(nextAudio)) { sendJsonMessage(400,false,"Invalid TTS settings"); return; }
    if (!validNotificationOutput(nextPresence, nextAudio)) { sendJsonMessage(400, false, "Invalid notification audio output"); return; }
    if (!validTimerOutput(nextPresence, nextAudio)) {
      sendJsonMessage(400, false, "Timer alarm needs a media player, audio URL and a known duration if repeat is enabled.");
      return;
    }
    if (!presence["nightWake"].isNull()) READ_BOOL(presence, "nightWake", nextPresence.nightWake);
    if (!presence["nightWakeLevel"].isNull())
      READ_INT(presence, "nightWakeLevel", 0, 255, nextPresence.nightWakeLevel, uint8_t);
    if (!presence["frameEvery"].isNull()) {
      READ_INT(presence, "frameEvery", 1, 30, nextPresence.frameEvery, uint8_t);
      if (!validFrameEvery(nextPresence.frameEvery)) {
        sendJsonMessage(400, false, "Invalid frame interval.");
        return;
      }
    }
    size_t n = 0;
    for (JsonVariantConst v : presence["entities"].as<JsonArrayConst>()) {
      const String id = (const char*)(v | "");
      if (n >= MAX_PRESENCE_ENTITIES || !validEntityId(id)) {
        sendJsonMessage(400, false, "invalid presence.entities");
        return;
      }
      nextPresence.entities[n++] = id;
    }
  }
  MqttSettings nextMqtt;
  if (root["mqtt"].is<JsonObjectConst>()) {
    JsonObjectConst mqtt = root["mqtt"].as<JsonObjectConst>();
    const char* host = nullptr;
    const char* user = nullptr;
    const char* prefix = nullptr;
    const char* deviceName = nullptr;
    if (mqtt.isNull() || !readBackupBool(mqtt, "enabled", nextMqtt.enabled, error, "mqtt.enabled") ||
        !readBackupString(mqtt, "host", 80, host, error, "mqtt.host") ||
        !readBackupInteger(mqtt, "port", 1, 65535, integer, error, "mqtt.port") ||
        !readBackupString(mqtt, "user", 127, user, error, "mqtt.user") ||
        !readBackupString(mqtt, "prefix", 127, prefix, error, "mqtt.prefix") ||
        (!mqtt["deviceName"].isNull() &&
         !readBackupString(mqtt, "deviceName", 48, deviceName, error, "mqtt.deviceName"))) {
      sendJsonMessage(400, false, error.length() ? error.c_str() : "Invalid MQTT settings");
      return;
    }
    nextMqtt.host = host;
    nextMqtt.port = (uint16_t)integer;
    nextMqtt.user = user;
    nextMqtt.prefix = prefix;
    nextMqtt.deviceName = deviceName ? deviceName : String(PRODUCT_NAME);
    if (!mqttNormalize(nextMqtt, error)) {
      sendJsonMessage(400, false, error.c_str());
      return;
    }
    const MqttSettings& stored = mqttSettings();
    if (nextMqtt.host == stored.host && nextMqtt.user == stored.user) nextMqtt.pass = stored.pass;
  }
#undef READ_INT
#undef READ_BOOL

  // Validate the deck before anything is applied, so a bad file changes nothing.
  String deckText;
  serializeJson(deckIn["config"], deckText);
  deck::DeckConfig parsed;
  String deckErr;
  if (!deck::deckConfigParse(deckText.c_str(), deckText.length(), parsed, &deckErr)) {
    sendJsonMessage(400, false, ("The deck in the backup is invalid: " + deckErr).c_str());
    return;
  }
  if (!deckApplyConfig(deckText, deckErr)) {
    sendJsonMessage(500, false, ("Could not store the deck: " + deckErr).c_str());
    return;
  }

  if (!mqttSaveSettings(nextMqtt)) {
    sendJsonMessage(500, false, "Could not store MQTT settings");
    return;
  }
  deck::wallInvalidateJobs();
  dispSettings = nextDisplay;
  dailyFeedId = nextDailyFeedId;
  dailyFeedBase = nextDailyFeedBase;
  netSettings = nextNetwork;
  backlightSettings = nextBacklight;
  ledSettings = nextLed;
  hapticSettings = nextHaptic;
  brightness = nextBrightness;
  presenceSettings = nextPresence;
  audioSettings = nextAudio;
  saveSettings();
  deckSetHeader(nextHeader);

  sendJsonMessage(200, true,
                  "Configuration restored. WiFi credentials were preserved. Restarting.",
                  true);
  scheduleRestart(1800);
}

// ---------------------------------------------------------------------------
//  Save handlers
// ---------------------------------------------------------------------------
// Screen page: brightness, night schedule, sleep.
static void handleSaveLight() {
  PresenceSettings nextPresence;
  nextPresence.sleepMin = (uint16_t)clampedArg("sleepMin", presenceSettings.sleepMin, 0, 1440);
  nextPresence.dimPct = server.arg("sleepMode") == "dim" ? (uint8_t)clampedArg("sleepDim", 10, 1, 100) : 0;
  nextPresence.nightWake = server.hasArg("nightWake");
  nextPresence.nightWakeLevel =
    (uint8_t)clampedArg("nightWakeLevel", presenceSettings.nightWakeLevel, 1, 255);
  nextPresence.frame = server.arg("sleepMode") == "frame";
  const int frameEvery = clampedArg("frameEvery", 5, 1, 30);
  if (!validFrameEvery(frameEvery)) {
    sendJsonMessage(400, false, "Invalid frame interval.");
    return;
  }
  nextPresence.frameEvery = frameEvery;
  nextPresence.frameClock = server.hasArg("frameClock");
  nextPresence.frameClockLarge = server.hasArg("frameClockSize") ? server.arg("frameClockSize") == "large" : presenceSettings.frameClockLarge;
  nextPresence.frameWeatherIcon = server.hasArg("frameWeatherIcon");
  nextPresence.frameWeatherEntity = server.hasArg("frameWeatherEntity") ? server.arg("frameWeatherEntity") : presenceSettings.frameWeatherEntity;
  nextPresence.frameWeatherEntity.trim();
  if (nextPresence.frameWeatherEntity.length() &&
      (!nextPresence.frameWeatherEntity.startsWith("weather.") || !validEntityId(nextPresence.frameWeatherEntity))) {
    sendJsonMessage(400, false, "Photo frame weather must be a weather entity (weather.object).");
    return;
  }
  nextPresence.frameWeatherTemperature = presenceSettings.frameWeatherTemperature;
  if (server.hasArg("frameWeatherTemperature")) {
    const String mode = server.arg("frameWeatherTemperature");
    if (mode != "0" && mode != "1" && mode != "2") {
      sendJsonMessage(400, false, "Invalid photo frame temperature mode.");
      return;
    }
    nextPresence.frameWeatherTemperature = (uint8_t)mode.toInt();
  }
  nextPresence.frameClockBackground = server.hasArg("frameClockBackground");
  nextPresence.frameAnim = server.hasArg("frameAnim");
  nextPresence.frameClockMove = server.hasArg("frameClockMove");
  nextPresence.mediaKeepAwake = server.hasArg("mediaKeepAwake");
  nextPresence.notifyEnabled = presenceSettings.notifyEnabled;
  nextPresence.notifyPersistent = presenceSettings.notifyPersistent;
  nextPresence.notifySeconds = presenceSettings.notifySeconds;
  nextPresence.notifyWake = presenceSettings.notifyWake;
  nextPresence.notifyQuiet = presenceSettings.notifyQuiet;
  nextPresence.notifySound = presenceSettings.notifySound;
  nextPresence.notifySpeechMode = presenceSettings.notifySpeechMode;
  nextPresence.notifySpeakTitle = presenceSettings.notifySpeakTitle;
  nextPresence.notifyStyle = presenceSettings.notifyStyle;
  nextPresence.notifyLocal = presenceSettings.notifyLocal;
  nextPresence.notifyRemote = presenceSettings.notifyRemote;
  nextPresence.notifyLocalFile = presenceSettings.notifyLocalFile;
  nextPresence.notifyPlayer = presenceSettings.notifyPlayer;
  nextPresence.notifyMedia = presenceSettings.notifyMedia;
  // Timer settings belong to the Time page; saving Screen must preserve them.
  nextPresence.timerLocal = presenceSettings.timerLocal;
  nextPresence.timerLocalFile = presenceSettings.timerLocalFile;
  nextPresence.timerRemote = presenceSettings.timerRemote;
  nextPresence.timerRepeat = presenceSettings.timerRepeat;
  nextPresence.timerDurationMs = presenceSettings.timerDurationMs;
  nextPresence.timerQuiet = presenceSettings.timerQuiet;
  nextPresence.timerPlayer = presenceSettings.timerPlayer;
  nextPresence.timerMedia = presenceSettings.timerMedia;
  size_t n = 0;
  for (size_t i = 0; i < MAX_PRESENCE_ENTITIES; i++) {
    String id = server.arg("presence" + String(i));
    id.trim();
    if (!id.length()) continue;
    if (!validEntityId(id)) {
      sendJsonMessage(400, false, "A presence entity is not an entity id (domain.object).");
      return;
    }
    nextPresence.entities[n++] = id;
  }

  // Older clients omit these fields. Preserve their page-return settings.
  if (server.hasArg("pageReturnMinutes") || server.hasArg("pageReturnPage")) {
    const String minutes = server.arg("pageReturnMinutes");
    const String page = server.arg("pageReturnPage");
    bool valid = server.hasArg("pageReturnPage") && minutes.length() && minutes.length() <= 4;
    for (size_t i = 0; valid && i < minutes.length(); ++i)
      valid = minutes[i] >= '0' && minutes[i] <= '9';
    if (!valid || minutes.toInt() > 1440) {
      sendJsonMessage(400, false, "Automatic page return must be 0 to 1440 minutes.");
      return;
    }
    String error;
    if (!deckSetPageReturn((uint16_t)minutes.toInt(), page, error)) {
      sendJsonMessage(400, false, error.c_str());
      return;
    }
  }
  brightness = (uint8_t)clampedArg("brightness", brightness, 0, 255);
  backlightSettings.nightEnabled = server.hasArg("nightEnabled") ? 1 : 0;
  backlightSettings.nightBrightness =
    (uint8_t)clampedArg("nightBrightness", backlightSettings.nightBrightness, 0, 255);
  backlightSettings.nightStartMinute =
    minuteOfDayArg("nightStart", backlightSettings.nightStartMinute);
  backlightSettings.nightEndMinute =
    minuteOfDayArg("nightEnd", backlightSettings.nightEndMinute);
  presenceSettings = nextPresence;
  saveSettings();
  refreshBacklightControl();  // re-evaluates both night intervals
  deckPresenceApply();
  sendJsonMessage(200, true, "Screen settings applied.");
}

// Hardware page: status LED, vibration motor, speaker.
static void handleSaveHardware() {
  LedSettings nextLed = ledSettings;
  nextLed.enabled = server.hasArg("ledEnabled") ? 1 : 0;
  nextLed.pin = (uint8_t)clampedArg("ledPin", nextLed.pin, 0, 48);
  nextLed.brightness = (uint8_t)clampedArg("ledBrightness", nextLed.brightness, 0, 255);
  nextLed.nightEnabled = server.hasArg("ledNightEnabled") ? 1 : 0;
  nextLed.nightBrightness =
    (uint8_t)clampedArg("ledNightBrightness", nextLed.nightBrightness, 0, 255);
  nextLed.nightStartMinute = minuteOfDayArg("ledNightStart", nextLed.nightStartMinute);
  nextLed.nightEndMinute = minuteOfDayArg("ledNightEnd", nextLed.nightEndMinute);
  nextLed.followDisplay = server.hasArg("ledFollowDisplay") ? 1 : 0;
  if (nextLed.enabled && !ledPinAllowed(nextLed.pin)) {
    sendJsonMessage(400, false,
                    "That LED GPIO is reserved, in use, or unsupported on this board.");
    return;
  }
  HapticSettings nextHaptic = hapticSettings;
  nextHaptic.enabled = server.hasArg("hapticEnabled");
  nextHaptic.pin = (uint8_t)clampedArg("hapticPin", nextHaptic.pin, 0, 48);
  nextHaptic.strength = (uint8_t)clampedArg("hapticStrength", nextHaptic.strength, HAPTIC_MIN_STRENGTH, 100);
  nextHaptic.pulseMs = (uint8_t)clampedArg("hapticMs", nextHaptic.pulseMs, HAPTIC_MIN_MS, HAPTIC_MAX_MS);
  if (nextHaptic.enabled && !ledPinAllowed(nextHaptic.pin)) {
    sendJsonMessage(400, false,
                    "That vibration motor GPIO is reserved, in use, or unsupported on this board.");
    return;
  }
  if (nextHaptic.enabled && nextLed.enabled && nextHaptic.pin == nextLed.pin) {
    sendJsonMessage(400, false, "The status LED and the vibration motor cannot share a GPIO.");
    return;
  }
  String ledEntity = server.arg("ledEntity");
  ledEntity.trim();
  if (ledEntity.length() && !ledEntity.startsWith("input_boolean.") &&
      !ledEntity.startsWith("input_number.") && !ledEntity.startsWith("light.")) {
    sendJsonMessage(400, false, "The LED entity must be an input_boolean, input_number or light.");
    return;
  }
  ledSettings = nextLed;
  hapticSettings = nextHaptic;
  if (!ledEntity.length()) ledSetHaLevel(LED_HA_NONE);  // the saved level replaces one set over MQTT
  saveSettings();
  initLed();
  initHaptic();
  refreshBacklightControl();  // the LED's own night interval
  String err;
  if (!deckSetLedEntity(ledEntity, err)) {
    sendJsonMessage(500, false, ("Saved, but the LED entity was not stored: " + err).c_str());
    return;
  }
  sendJsonMessage(200, true, "Hardware settings applied.");
}

static bool cacheCompanionVoice(const String& choice, String& err);
static bool saveVoiceForm() {
    if (!agentModulePresent()) { sendJsonMessage(409,false,"Start the Voice Assist extension first");return false; }
    const String enabled = server.arg("voiceWakeEnabled");
    const String speaker=server.arg("voiceInternalSpeaker"),mic=server.arg("voiceMicrophone");
    if((server.hasArg("voiceInternalSpeaker")&&speaker!="0"&&speaker!="1")||
       (server.hasArg("voiceMicrophone")&&mic!="0"&&mic!="1")){
      sendJsonMessage(400,false,"Invalid voice controls");return false;
    }
    const int cutoff=server.arg("voiceWakeCutoff").toInt(), window=server.arg("voiceWakeWindow").toInt(),
              step=server.arg("voiceWakeStep").toInt(), arena=server.arg("voiceWakeArena").toInt();
    if ((enabled!="0" && enabled!="1") || cutoff<1 || cutoff>100 || window<1 || window>20 ||
        step<5 || step>30 || arena<16000 || arena>131072 ||
        !server.hasArg("voiceWakeSound") || !server.hasArg("voiceEndSound")) {
      sendJsonMessage(400,false,"Invalid or incomplete voice settings"); return false;
    }
    String err;
    const String wake=server.arg("voiceWakeSound"), end=server.arg("voiceEndSound");
    JsonDocument previous; agentChimeSettingsJson(previous.to<JsonObject>());
    const String oldWake=previous["wake"] | "", oldEnd=previous["end"] | "";
    if (!cacheCompanionVoice(wake,err) || !cacheCompanionVoice(end,err)) {
      if (wake!=oldWake && wake!=oldEnd) audioVoiceCacheRemove(wake);
      if (end!=oldWake && end!=oldEnd) audioVoiceCacheRemove(end);
      sendJsonMessage(400,false,err.c_str());return false;
    }
    if (!agentSaveAudioVoiceSettings(wake,end,
                                    enabled=="1",cutoff,window,step,arena,server.arg("voiceConversationMode"),err,
                                    speaker.length()?speaker.toInt():-1,mic.length()?mic.toInt():-1)) {
      // A partial settings write may have selected a cue; preserve active cache files.
      JsonDocument active; agentChimeSettingsJson(active.to<JsonObject>());
      const String activeWake=active["wake"] | "", activeEnd=active["end"] | "";
      if (wake!=activeWake && wake!=activeEnd && wake!=oldWake && wake!=oldEnd) audioVoiceCacheRemove(wake);
      if (end!=activeWake && end!=activeEnd && end!=oldWake && end!=oldEnd) audioVoiceCacheRemove(end);
      sendJsonMessage(400,false,err.c_str()); return false;
    }
    if (oldWake!=wake && oldWake!=end) audioVoiceCacheRemove(oldWake);
    if (oldEnd!=wake && oldEnd!=end && oldEnd!=oldWake) audioVoiceCacheRemove(oldEnd);
    return true;
}
static void handleSaveVoice() {
  if (saveVoiceForm()) sendJsonMessage(200,true,"Voice settings saved.");
}

static void handleSaveSounds() {
  AudioSettings next = audioSettings;
#if !defined(BOARD_IS_JC8012P4A1C) || defined(BOARD_IS_WAVESHARE_7B)
  next.enabled = server.hasArg("audioEnabled");
  next.volume = (uint8_t)clampedArg("audioVolume", next.volume, 0, 100);
  next.nightMute = server.hasArg("audioNight");
  next.click = server.hasArg("audioClick");
#endif
  next.remoteEnabled = server.hasArg("audioRemoteEnabled");
  if (server.hasArg("audioRemotePlayback")) {
    const String mode = server.arg("audioRemotePlayback");
    if (mode != "normal" && mode != "announce") {
      sendJsonMessage(400, false, "Invalid remote audio playback mode."); return;
    }
    next.remoteAnnounce = mode == "announce";
  }
  next.defaultPlayer = server.arg("audioDefaultPlayer"); next.defaultPlayer.trim();
  next.ttsEnabled = server.hasArg("audioTtsEnabled"); next.ttsCache = server.hasArg("audioTtsCache");
  next.ttsProvider = server.arg("audioTtsProvider"); next.ttsProvider.trim();
  next.ttsPlayer = server.arg("audioTtsPlayer"); next.ttsPlayer.trim();
  next.ttsLanguage = server.arg("audioTtsLanguage"); next.ttsLanguage.trim();
  next.ttsVoice = server.arg("audioTtsVoice"); next.ttsVoice.trim();
  if (!validTtsSettings(next)) { sendJsonMessage(400,false,"Select a valid TTS provider and media player."); return; }
  if (!validAudioPlayer(next.defaultPlayer)) { sendJsonMessage(400, false, "Invalid default media player."); return; }
  if (!validNotificationOutput(presenceSettings, next) || !validTimerOutput(presenceSettings, next)) {
    sendJsonMessage(400, false, "A notification or timer uses the default player. Select a player or configure an override first."); return;
  }
  audioSettings = next;
  saveSettings();
  audioInit();
  sendJsonMessage(200, true, "Audio settings saved.");
}

static void handleSaveAdvanced() {
  MqttSettings next = mqttSettings();
  next.enabled = server.hasArg("mqttEnabled");
  next.host = server.arg("mqttHost");
  const String port = server.arg("mqttPort");
  bool digits = port.length() > 0 && port.length() <= 5;
  for (size_t i = 0; i < port.length(); i++) digits = digits && isDigit(port[i]);
  if (!digits || port.toInt() < 1 || port.toInt() > 65535) {
    sendJsonMessage(400, false, "MQTT port must be 1..65535");
    return;
  }
  next.port = (uint16_t)port.toInt();
  next.user = server.arg("mqttUser");
  next.prefix = server.arg("mqttPrefix");
  next.deviceName = server.arg("mqttDeviceName");
  if (server.hasArg("mqttClearPass")) next.pass = "";
  else if (server.arg("mqttPass").length()) next.pass = server.arg("mqttPass");
  String error;
  if (!mqttNormalize(next, error)) {
    sendJsonMessage(400, false, error.c_str());
    return;
  }
  if (!mqttSaveSettings(next)) {
    sendJsonMessage(500, false, "Could not store MQTT settings");
    return;
  }
  saveSettings();
  sendJsonMessage(200, true, "Advanced settings applied.");
}

static void handleLedPreview() {
  const bool enabled = server.hasArg("ledEnabled");
  const uint8_t pin = (uint8_t)clampedArg("ledPin", ledSettings.pin, 0, 48);
  const uint8_t level =
    (uint8_t)clampedArg("ledBrightness", ledSettings.brightness, 0, 255);
  if (server.hasArg("stop")) {
    clearLedPreview();
    sendJsonMessage(200, true, "Preview ended.");
    return;
  }
  if (enabled && (!ledPinAllowed(pin) || (hapticSettings.enabled && hapticSettings.pin == pin))) {
    sendJsonMessage(400, false,
                    "That LED GPIO is reserved, in use, or unsupported on this board.");
    return;
  }
  previewLed(enabled, pin, level);
  sendJsonMessage(200, true, "Preview applied.");
}

static void handleHapticTest() {
  const uint8_t pin = (uint8_t)clampedArg("hapticPin", hapticSettings.pin, 0, 48);
  const uint8_t strength =
    (uint8_t)clampedArg("hapticStrength", hapticSettings.strength, HAPTIC_MIN_STRENGTH, 100);
  const uint8_t ms = (uint8_t)clampedArg("hapticMs", hapticSettings.pulseMs, HAPTIC_MIN_MS, HAPTIC_MAX_MS);
  if (!hapticTest(pin, strength, ms)) {
    sendJsonMessage(400, false,
                    "That GPIO is reserved, used by the status LED, or unsupported on this board.");
    return;
  }
  sendJsonMessage(200, true, "Pulse sent.");
}

static bool multipartRequest();

// Speaker: status and sound files, Test buttons, WAV upload and delete.
static void handleAudioGet() {
  JsonDocument doc;
  audioStatusJson(doc["status"].to<JsonObject>());
  doc["dir"] = audioDir();
  doc["onSd"] = deck::wallOnSd();
  doc["free"] = deck::wallFreeBytes();
  audioFilesJson(doc["files"].to<JsonArray>());
  audioCompanionJson(doc["companion"].to<JsonArray>());
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// Capability-only GET/HEAD: a player does not need portal credentials.
// The random token is limited to one validated WAV name and expires.
static void handleAudioStream() {
  const String name = server.arg("n");
  if (!audioSettings.remoteEnabled || !audioRemoteAuthorized(name, server.arg("key"))) {
    server.send(404, "text/plain", "Sound unavailable"); return;
  }
  File file = deck::wallFs().open(String(audioDir()) + "/" + name, "r");
  if (!file || file.isDirectory() || !file.size()) {
    server.send(404, "text/plain", "Sound unavailable"); return;
  }
  const size_t size = file.size();
  size_t first = 0, last = size - 1;
  const String range = server.header("Range");
  bool partial = range.length() != 0;
  if (partial) {
    const int dash = range.indexOf('-', 6);
    bool valid = range.startsWith("bytes=") && dash >= 6 && range.indexOf(',') < 0;
    const String left = valid ? range.substring(6, dash) : String();
    const String right = valid ? range.substring(dash+1) : String();
    auto number = [](const String& v, size_t& out) {
      if (!v.length() || v.length() > 10) return false;
      uint64_t x = 0;
      for (char ch : v) { if (ch < '0' || ch > '9') return false; x = x*10 + ch-'0'; }
      if (x > SIZE_MAX) return false;
      out = (size_t)x; return true;
    };
    if (valid && !left.length()) {
      size_t suffix = 0;
      valid = number(right, suffix) && suffix > 0;
      if (valid) first = suffix >= size ? 0 : size-suffix;
    } else if (valid) {
      valid = number(left, first) && first < size;
      if (valid && right.length()) { valid = number(right, last); last = min(last, size-1); }
      valid = valid && last >= first;
    }
    if (!valid) {
      server.sendHeader("Content-Range", String("bytes */") + (unsigned long)size);
      server.send(416, "text/plain", "Invalid range"); return;
    }
  }
  if (!file.seek(first)) { server.send(500, "text/plain", "Cannot read sound"); return; }
  size_t remaining = last-first+1;
  uint8_t* chunk = (uint8_t*)malloc(2048);
  if (!chunk) { server.send(503, "text/plain", "Out of memory"); return; }
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Accept-Ranges", "bytes");
  if (partial) server.sendHeader("Content-Range", String("bytes ") + (unsigned long)first + "-" + (unsigned long)last + "/" + (unsigned long)size);
  server.setContentLength(remaining);
  server.send(partial ? 206 : 200, "audio/wav", "");
  if (server.method() != HTTP_HEAD) {
    WiFiClient client = server.client();
    bool ok = true;
    while (remaining && ok) {
      const size_t wanted = min(remaining, (size_t)2048);
      const size_t got = file.read(chunk, wanted);
      if (got != wanted) { ok = false; break; }
      ok = writeClientAll(client, chunk, got);
      remaining -= got;
      esp_task_wdt_reset(); delay(0);
    }
    if (!ok) { debugSerial.println("Audio stream incomplete"); client.stop(); }
  }
  free(chunk);
}

static void handleAudioTest() {
  const uint8_t vol = (uint8_t)clampedArg("vol", audioSettings.volume, 0, 100);
  const String kind = server.arg("kind");
  if (kind == "tts") {
    const String player = audioSettings.ttsPlayer.length() ? audioSettings.ttsPlayer : audioSettings.defaultPlayer;
    String message = server.arg("message"); message.trim();
    if (!audioSettings.remoteEnabled || !audioSettings.ttsEnabled || !validTtsSettings(audioSettings) ||
        !message.length() || message.length() > 300) {
      sendJsonMessage(400,false,"Save TTS settings first and enter a message of 1-300 bytes."); return;
    }
    JsonDocument doc;
    doc["media_player_entity_id"] = player; doc["message"] = message;
    doc["cache"] = audioSettings.ttsCache;
    if (audioSettings.ttsLanguage.length()) doc["language"] = audioSettings.ttsLanguage;
    if (audioSettings.ttsVoice.length()) doc["options"]["voice"] = audioSettings.ttsVoice;
    String data; serializeJson(doc,data);
    if (!deck::haCallService("tts","speak",audioSettings.ttsProvider,data)) {
      sendJsonMessage(503,false,"Home Assistant TTS request unavailable"); return;
    }
    sendJsonMessage(200,true,"Speech requested."); return;
  }
  if (kind == "remote") {
    const String name = server.arg("file");
    const String player = audioSettings.defaultPlayer;
    if (!audioSettings.remoteEnabled || !player.length() || (!audioRemoteName(name) && !name.startsWith("media-source://media_source/local/tactula-sounds/"))) {
      sendJsonMessage(400, false, "Enable remote audio and save a default media player first."); return;
    }
    const String url = audioRemoteUrl(name);
    if (!url.length()) { sendJsonMessage(404, false, "Sound unavailable"); return; }
    const String data = audioHaPlaybackData(url, audioSettings.remoteAnnounce);
    if (!deck::haCallService("media_player", "play_media", player, data)) {
      sendJsonMessage(503, false, "Home Assistant audio request unavailable"); return;
    }
    sendJsonMessage(200, true, "Remote playback requested."); return;
  }
  if (kind == "ha") {
    if (!audioPlayHa(server.arg("path"), vol)) {
      sendJsonMessage(400,false,"Enable the local speaker and supply a Home Assistant media path."); return;
    }
    sendJsonMessage(202,true,"Playback queued."); return;
  }
  if (kind == "tone") {
    if (!audioPlayTone((uint16_t)clampedArg("hz", 880, 50, 10000), (uint16_t)clampedArg("ms", 400, 10, 5000), vol)) {
      sendJsonMessage(500, false, "The audio task did not start.");
      return;
    }
    sendJsonMessage(200, true, "Playing.");
    return;
  }
  static const char* const names[SND_COUNT] = {"click", "timer"};
  int s = -1;
  for (int i = 0; i < SND_COUNT; i++)
    if (kind == names[i]) s = i;
  String err;
  if (s < 0) err = "unknown sound";
  else if (!audioTest((AudioSound)s, vol, server.arg("file"), err)) {}
  else {
    sendJsonMessage(200, true, "Playing.");
    return;
  }
  sendJsonMessage(400, false, err.c_str());
}

static void handleAudioStop() {
  audioStop();
  sendJsonMessage(200, true, "Stopped.");
}

static File audioUpload;
static String audioUploadError;
static bool audioUploadDone;
static uint64_t audioUploadRoom;
static constexpr uint32_t AUDIO_MAX_UPLOAD = 4u * 1024 * 1024;
static String audioUploadPath() { return String(audioDir()) + "/upload.up"; }

#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
static File nativeUploadFile;
static bool nativeUploadDone=false;
static String nativeUploadError;
static void nativeUploadChunk() {
  if(deck::extensionBusy()){nativeUploadDone=false;nativeUploadError="Extension operation running";return;}
  if (!deckAuth::enabled() || !multipartRequest()) return;
  HTTPUpload& up=server.upload();
  if (up.status==UPLOAD_FILE_START) {
    nativeUploadDone=false; nativeUploadError="";
    if (nativeUploadFile) nativeUploadFile.close();
    if (!deck::deckFsReady()) { nativeUploadError="Storage unavailable"; return; }
    nativeUploadFile=LittleFS.open("/native-module.tmp","w");
    if (!nativeUploadFile) nativeUploadError="Cannot stage ELF";
  } else if (up.status==UPLOAD_FILE_WRITE) {
    esp_task_wdt_reset();
    if (!nativeUploadFile || nativeUploadError.length()) return;
    if (nativeUploadFile.size()>deck::NATIVE_MAX_ELF_BYTES ||
        up.currentSize>deck::NATIVE_MAX_ELF_BYTES-nativeUploadFile.size() ||
        nativeUploadFile.write(up.buf,up.currentSize)!=up.currentSize) nativeUploadError="ELF too large or storage full";
  } else if (up.status==UPLOAD_FILE_END || up.status==UPLOAD_FILE_ABORTED) {
    if (nativeUploadFile) nativeUploadFile.close();
    nativeUploadDone=up.status==UPLOAD_FILE_END && !nativeUploadError.length();
  }
}
static void nativeUploadFinish() {
  if(deck::extensionBusy()){sendJsonMessage(409,false,"Extension operation running");return;}
  bool ok=nativeUploadDone && multipartRequest();
  nativeUploadDone=false;
  if (ok) {
    File f=LittleFS.open("/native-module.tmp","r");
    uint8_t h[4];
    ok=f && f.size()>=52 && f.read(h,4)==4 && h[0]==0x7f && h[1]=='E' && h[2]=='L' && h[3]=='F';
    f.close();
  }
  String message;
  if (ok) ok=deck::nativeInstall(server.arg("id"),nativeUploadError,&message);
  if (!ok) LittleFS.remove("/native-module.tmp");
  sendJsonMessage(ok?200:400,ok,ok?message.c_str():(nativeUploadError.length()?nativeUploadError.c_str():"ELF upload failed"));
}
#endif

static uint8_t* wakeUploadBuffer=nullptr;
static size_t wakeUploadLength=0;
static bool wakeUploadOk=false;
static void clearWakeUpload(){
  heap_caps_free(wakeUploadBuffer);wakeUploadBuffer=nullptr;wakeUploadLength=0;wakeUploadOk=false;
}
static void receiveWakeUpload(){
  HTTPUpload& up=server.upload();
  if(up.status==UPLOAD_FILE_START){
    clearWakeUpload();
    if(!agentModulePresent()||agentWakeEnabled()||!multipartRequest())return;
    wakeUploadBuffer=(uint8_t*)heap_caps_malloc(WAKE_MODEL_MAX,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  }else if(up.status==UPLOAD_FILE_WRITE){
    if(!wakeUploadBuffer)return;
    if(up.currentSize>WAKE_MODEL_MAX-wakeUploadLength){clearWakeUpload();return;}
    memcpy(wakeUploadBuffer+wakeUploadLength,up.buf,up.currentSize);wakeUploadLength+=up.currentSize;
  }else if(up.status==UPLOAD_FILE_END){
    wakeUploadOk=wakeUploadBuffer&&wakeUploadLength>=8;
  }else if(up.status==UPLOAD_FILE_ABORTED)clearWakeUpload();
}
static void finishWakeUpload(){
  String err;
  bool ok=wakeUploadOk&&agentModulePresent()&&!agentWakeEnabled()&&multipartRequest()&&wakeStoreModel(wakeUploadBuffer,wakeUploadLength,err);
  clearWakeUpload();
  sendJsonMessage(ok?200:400,ok,ok?"Wake word model stored.":err.length()?err.c_str():"Disable wake word and upload one valid TFLite model (max 256 KiB).");
}

static void handleAudioUpload() {
  if (!multipartRequest()) return;
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    audioUploadError = "";
    audioUploadDone = false;
    if (audioUpload) audioUpload.close();
    if (!deck::wallOnSd() && !deck::deckFsReady()) audioUploadError = "file system not available";
    else if (!audioValidName(server.arg("n"))) audioUploadError = "the name must be letters, digits, - _ . and end in .wav";
    else {
      if (deck::wallOnSd()) deck::wallFs().mkdir(deck::sdLayout().root);
      deck::wallFs().mkdir(audioDir());
      deck::wallFs().remove(audioUploadPath());
      audioUploadRoom = deck::wallFreeBytes();
      audioUpload = deck::wallFs().open(audioUploadPath(), "w");
      if (!audioUpload) audioUploadError = "cannot create the file";
    }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    esp_task_wdt_reset();
    if (audioUploadError.length() || !audioUpload) return;
    const uint32_t size = audioUpload.size() + up.currentSize;
    if (size > AUDIO_MAX_UPLOAD) audioUploadError = "the file is larger than 4 MB";
    else if (audioUploadRoom < deck::WALL_RESERVE + size) audioUploadError = "storage full";
    else if (audioUpload.write(up.buf, up.currentSize) != up.currentSize) audioUploadError = "storage full";
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (audioUpload) audioUpload.close();
    if (up.status == UPLOAD_FILE_ABORTED) audioUploadError = "upload aborted";
    audioUploadDone = up.status == UPLOAD_FILE_END && !audioUploadError.length();
  }
}

static void handleAudioUploadFinish() {
  const String name = server.arg("n");
  String err = audioUploadError;
  const bool done = audioUploadDone;
  audioUploadError = "";
  audioUploadDone = false;
  if (!err.length() && (!multipartRequest() || !done)) err = "expected a WAV file upload";
  if (!err.length() && !audioValidName(name)) err = "the name must be letters, digits, - _ . and end in .wav";
  // The upload is checked before it replaces a stored sound of the same name.
  uint32_t rate, ms;
  uint8_t ch;
  if (!err.length()) audioProbeFile(audioUploadPath(), rate, ch, ms, err);
  if (!err.length()) {
    const String path = String(audioDir()) + "/" + name;
    deck::wallFs().remove(path);
    if (!deck::wallFs().rename(audioUploadPath(), path)) err = "could not store the file";
    audioFilesChanged();
  }
  if (err.length()) {
    deck::wallFs().remove(audioUploadPath());
    sendJsonMessage(400, false, err.c_str());
    return;
  }
  sendJsonMessage(200, true, "Sound stored.");
}

static void handleAudioDelete() {
  const String name = server.arg("n");
  if (!audioValidName(name) || !deck::wallFs().remove(String(audioDir()) + "/" + name)) {
    sendJsonMessage(404, false, "sound not found");
    return;
  }
  // Events that used it go back to the built-in sound.
  bool changed = false;
  if (presenceSettings.timerLocalFile == name) { presenceSettings.timerLocalFile = ""; changed = true; }
  if (presenceSettings.notifyLocalFile == name) { presenceSettings.notifyLocalFile = ""; changed = true; }
  if (changed) saveSettings();
  audioFilesChanged();
  sendJsonMessage(200, true, changed ? "Sound deleted; its events use the built-in sound." : "Sound deleted.");
}

// The card is mounted only at boot, so a change restarts.
static void handleSaveSd() {
  const bool on = server.hasArg("sdCard");
  if (on == dispSettings.sdCard) {
    sendJsonMessage(200, true, "No change.");
    return;
  }
  const auto sdPin = [](uint8_t pin) { return pin >= 10 && pin <= 13; };
  const char* user = nullptr;
  uint8_t pin = 0;
  if (on && ledSettings.enabled && sdPin(ledSettings.pin)) user = "status LED", pin = ledSettings.pin;
  else if (on && hapticSettings.enabled && sdPin(hapticSettings.pin))
    user = "vibration motor", pin = hapticSettings.pin;
  if (user) {
    const String msg = String("The ") + user + " uses GPIO " + pin +
                       ", which the microSD card needs. Move or disable it first.";
    sendJsonMessage(400, false, msg.c_str());
    return;
  }
  dispSettings.sdCard = on;
  saveSettings();
  scheduleRestart(1000);
  sendJsonMessage(200, true, "Saved. Restarting...", true);
}

// The card is formatted at the next boot, before anything opens it.
static void handleSdFormat() {
  if (server.arg("confirmation") != "FORMAT") {
    sendJsonMessage(400, false, "Confirmation required.");
    return;
  }
  if (!dispSettings.sdCard) {
    sendJsonMessage(400, false, "Turn on Use the microSD card first.");
    return;
  }
  if (!deck::wallSdFormatRequest()) {
    sendJsonMessage(500, false, "Could not save the format request.");
    return;
  }
  scheduleRestart(1000);
  sendJsonMessage(200, true, "Formatting the card. Restarting...", true);
}

// Wallpapers page: gallery source, Daily download and Glass rotation.
static void handleSaveWallpapers() {
  int every = dispSettings.wallEvery, order = dispSettings.wallOrder;
  if (server.hasArg("wallEvery")) {
    const String value = server.arg("wallEvery");
    every = value.toInt();
    if (String(every) != value || !validWallEvery(every)) {
      sendJsonMessage(400, false, "invalid wallEvery");
      return;
    }
  }
  if (server.hasArg("wallOrder")) {
    const String value = server.arg("wallOrder");
    if (value != "0" && value != "1") {
      sendJsonMessage(400, false, "invalid wallOrder");
      return;
    }
    order = value.toInt();
  }
  DisplaySettings nextDisplay = dispSettings;
  if (server.hasArg("wallSource")) {
    const String source = server.arg("wallSource");
    if (source != "0" && source != "1" && source != "2" && source != "3") {
      sendJsonMessage(400, false, "invalid wallSource");
      return;
    }
    nextDisplay.wallSource = source.toInt();
  }
  if (server.hasArg("dailyMirror")) {
    const String mirror = server.arg("dailyMirror");
    if (mirror != "0" && mirror != "1" && mirror != "2") {
      sendJsonMessage(400, false, "invalid dailyMirror");
      return;
    }
    nextDisplay.dailyMirror = mirror.toInt();
  }
  normalizeWallpaperSource(nextDisplay);
  if (deck::dailyRunning() && nextDisplay.wallSource != dispSettings.wallSource) {
    sendJsonMessage(409, false, "Wait for the current wallpaper download to finish before changing provider.");
    return;
  }
  // Companion endpoint is discovered from authenticated MQTT; no feed key or URL.
  int dailyMax = dispSettings.dailyMax;
  if (server.hasArg("dailyMax")) {
    dailyMax = server.arg("dailyMax").toInt();
    if (!validDailyMax(dailyMax) || String(dailyMax) != server.arg("dailyMax")) {
      sendJsonMessage(400, false, "invalid dailyMax");
      return;
    }
  }
  dispSettings.dailyMax = dailyMax;
  deck::wallInvalidateJobs();
  dispSettings.wallEvery = every;
  dispSettings.wallOrder = order;
  const uint8_t oldSource = dispSettings.wallSource;
  const uint32_t oldPlan = dispSettings.dailyOrient << 8 | dispSettings.dailyCount;
  const bool sourceChanged = nextDisplay.wallSource != oldSource ||
      nextDisplay.dailyMirror != dispSettings.dailyMirror;
  dispSettings.wallSource = nextDisplay.wallSource;
  dispSettings.wallDaily = nextDisplay.wallDaily;
  dispSettings.dailyMirror = nextDisplay.dailyMirror;
  dispSettings.dailyHour = (uint8_t)clampedArg("dailyHour", dispSettings.dailyHour, 0, 23);
  dispSettings.dailyOrient = (uint8_t)clampedArg("dailyOrient", dispSettings.dailyOrient, 0, 2);
  dispSettings.dailyCount = (uint8_t)clampedArg("dailyCount", dispSettings.dailyCount, 1, DAILY_MAX_COUNT);
  saveSettings();
  if (dispSettings.wallSource != oldSource) deck::wallSetSource(dispSettings.wallSource);
  // A new plan fetches again today instead of waiting for the hour.
  if (sourceChanged || oldPlan != (uint32_t)(dispSettings.dailyOrient << 8 | dispSettings.dailyCount))
    deck::dailyReplan();
  sendJsonMessage(200, true, "Wallpaper settings applied.");
}

static void handleSaveDisplay() {
  deck::wallInvalidateJobs();
  const uint8_t oldRotation = dispSettings.rotation;
  const uint8_t oldTheme = dispSettings.theme;
  const uint8_t oldRadius = dispSettings.tactulaRadius;
  const uint8_t oldPadding = dispSettings.tactulaPadding;
  dispSettings.tactulaRadius = (uint8_t)clampedArg("tactulaRadius", oldRadius, 0, TACTULA_RADIUS_MAX);
  dispSettings.tactulaPadding = (uint8_t)clampedArg("tactulaPadding", oldPadding, 0, TACTULA_PADDING_MAX);
  if (server.hasArg("theme")) dispSettings.theme = normalizeDisplayTheme(server.arg("theme").toInt());
  const uint32_t oldGlass = dispSettings.glassOn << 24 | dispSettings.glassTint << 16 |
                            dispSettings.glassBlur << 8 | dispSettings.glassDim;
  const bool oldAuto = dispSettings.glassAutoText;
  dispSettings.glassAutoText = server.hasArg("glassAutoText");
  dispSettings.glassTint = (uint8_t)clampedArg("glassTint", dispSettings.glassTint, 0, 100);
  dispSettings.glassBlur = (uint8_t)clampedArg("glassBlur", dispSettings.glassBlur, 0, 24);
  dispSettings.glassDim = (uint8_t)clampedArg("glassDim", dispSettings.glassDim, 0, 100);
  dispSettings.glassOn = (uint8_t)clampedArg("glassOn", dispSettings.glassOn, 20, 100);
  const bool glassChanged = oldAuto != dispSettings.glassAutoText ||
                            oldGlass != (uint32_t)(dispSettings.glassOn << 24 | dispSettings.glassTint << 16 |
                                                   dispSettings.glassBlur << 8 | dispSettings.glassDim);
  dispSettings.rotation = (uint8_t)clampedArg("rotation", dispSettings.rotation, 0, 3);
  dispSettings.tempScaleMax = (uint16_t)clampedArg("tempScale", dispSettings.tempScaleMax, 1, 500);
  dispSettings.powerScaleW = (uint16_t)clampedArg("powerScale", dispSettings.powerScaleW, 1, 65535);
  dispSettings.warnThresholdPct =
    (uint8_t)clampedArg("warnThreshold", dispSettings.warnThresholdPct, 0, 100);
  dispSettings.tileFx = (uint8_t)clampedArg("tileFx", dispSettings.tileFx, 0, 5);
  dispSettings.fxTouch = (uint8_t)clampedArg("fxTouch", dispSettings.fxTouch, 0, 4);
  dispSettings.fxToggle = (uint8_t)clampedArg("fxToggle", dispSettings.fxToggle, 0, 4);
  dispSettings.fxPage = (uint8_t)clampedArg("fxPage", dispSettings.fxPage, 0, 4);
  dispSettings.fxCard = (uint8_t)clampedArg("fxCard", dispSettings.fxCard, 0, 3);

  saveSettings();
  if (dispSettings.rotation != oldRotation || dispSettings.theme != oldTheme) applyDisplaySettings();
  else if (glassChanged || (dispSettings.theme == THEME_TACTULA &&
           (dispSettings.tactulaRadius != oldRadius || dispSettings.tactulaPadding != oldPadding)))
    deckReloadWallpaper(false);
  sendJsonMessage(200, true, "Display settings applied.");
}

static void handleNotify() {
  if (!server.hasArg("plain")) { sendJsonMessage(400, false, "Empty body"); return; }
  String error;
  if (!deckReceiveNotification(server.arg("plain"), error)) {
    sendJsonMessage(400, false, error.c_str()); return;
  }
  sendJsonMessage(200, true, "Notification accepted");
}

static void handleSaveNotifications() {
  const String mode = server.arg("notifyMode");
  if (mode != "auto" && mode != "persistent") {
    sendJsonMessage(400, false, "Invalid notification mode."); return;
  }
  PresenceSettings next = presenceSettings;
  next.notifyLocal = server.hasArg("notifyLocal");
  next.notifyRemote = server.hasArg("notifyRemote");
  next.notifyLocalFile = server.arg("notifyLocalFile"); next.notifyLocalFile.trim();
  next.notifyPlayer = server.arg("notifyPlayer"); next.notifyPlayer.trim();
  next.notifyMedia = server.arg("notifyMedia"); next.notifyMedia.trim();
  if (!validNotificationOutput(next)) { sendJsonMessage(400, false, "Invalid notification sound or media player."); return; }
  presenceSettings = next;
  presenceSettings.notifyEnabled = server.hasArg("notifyEnabled");
  presenceSettings.notifyPersistent = mode == "persistent";
  presenceSettings.notifySeconds = (uint16_t)clampedArg("notifySeconds", 6, 3, 120);
  presenceSettings.notifyWake = server.hasArg("notifyWake");
  presenceSettings.notifyQuiet = server.hasArg("notifyQuiet");
  presenceSettings.notifySound = server.hasArg("notifySound");
  presenceSettings.notifySpeechMode = (uint8_t)clampedArg("notifySpeechMode", 0, 0, 2);
  presenceSettings.notifySpeakTitle = server.hasArg("notifySpeakTitle");
  presenceSettings.notifyStyle = (uint8_t)clampedArg("notifyStyle", presenceSettings.notifyStyle, 0, 3);
  saveSettings();
  sendJsonMessage(200, true, "Notification settings saved.");
}

// Browser detection is local, once per unconfigured device. Never overwrite
// a stored timezone or manual override from a visiting browser.
static bool validTimezoneRule(const String& rule) {
  if (!rule.length() || rule.length() >= sizeof(netSettings.timezoneStr)) return false;
  for (size_t i = 0; i < rule.length(); ++i) {
    const char c = rule[i];
    if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
          (c >= '0' && c <= '9') || c == '+' || c == '-' || c == ':' ||
          c == ',' || c == '.' || c == '/' || c == '<' || c == '>')) return false;
  }
  return true;
}
static void handleAutoTimezone() {
  if (netSettings.timezoneIndex != TZ_MODE_AUTO || netSettings.timezoneStr[0]) {
    sendJsonMessage(200, true, "Timezone already configured.");
    return;
  }
  const String rule = server.arg("timezone");
  if (!validTimezoneRule(rule)) {
    sendJsonMessage(400, false, "Invalid timezone rule.");
    return;
  }
  strlcpy(netSettings.timezoneStr, rule.c_str(), sizeof(netSettings.timezoneStr));
  saveSettings();
  configTzTime(netSettings.timezoneStr, "pool.ntp.org", "time.nist.gov");
  refreshBacklightControl();
  sendJsonMessage(200, true, "Timezone detected.");
}
static void handleSaveClock() {
  uint8_t dateStyle = netSettings.dateFormat & 7;
  bool dateOrdinal = netSettings.dateFormat & 8;
  if (server.hasArg("dateFormat")) {
    const String value = server.arg("dateFormat");
    if (value.length() != 1 || value[0] < '0' || value[0] > '5') {
      sendJsonMessage(400, false, "Invalid date format."); return;
    }
    dateStyle = value[0] - '0';
  }
  if (server.hasArg("dateOrdinal")) {
    const String value = server.arg("dateOrdinal");
    if (value != "0" && value != "1") {
      sendJsonMessage(400, false, "Invalid ordinal setting."); return;
    }
    dateOrdinal = value == "1";
  }
  const String rule = server.hasArg("timezone") ? server.arg("timezone") : String(netSettings.timezoneStr);
  const String mode = server.hasArg("timezoneMode") ? server.arg("timezoneMode") :
      server.hasArg("timezone") ? (rule.length() ? "manual" : "auto") :
      (netSettings.timezoneIndex == TZ_MODE_AUTO ? "auto" : "manual");
  if ((mode != "auto" && mode != "manual") ||
      (rule.length() && !validTimezoneRule(rule)) || (mode == "manual" && !rule.length() && (server.hasArg("timezoneMode") || server.hasArg("timezone")))) {
    sendJsonMessage(400, false, "Choose a valid timezone rule or automatic detection.");
    return;
  }
  if (server.hasArg("timerSettings")) {
    PresenceSettings nextPresence = presenceSettings;
    nextPresence.timerLocal = server.hasArg("timerLocal");
    if (server.hasArg("timerLocalFile")) nextPresence.timerLocalFile = server.arg("timerLocalFile");
    nextPresence.timerRemote = server.hasArg("timerRemote");
    nextPresence.timerRepeat = server.hasArg("timerRepeat");
    nextPresence.timerDurationMs = (uint32_t)clampedArg("timerDurationMs", 0, 0, 10800000);
    nextPresence.timerQuiet = server.hasArg("timerQuiet");
    nextPresence.timerPlayer = server.arg("timerPlayer");
    nextPresence.timerMedia = server.arg("timerMedia");
    nextPresence.timerPlayer.trim();
    nextPresence.timerMedia.trim();
    // Companion alarm URLs carry duration metadata; never send that suffix to HA.
    const int durationTag = nextPresence.timerMedia.lastIndexOf("#tactula-duration-ms=");
    if (durationTag >= 0) {
      const String ms = nextPresence.timerMedia.substring(durationTag + 21);
      bool digits = ms.length() > 0 && ms.length() <= 8;
      for (size_t i=0; i<ms.length(); ++i)
        if (ms[i] < '0' || ms[i] > '9') digits = false;
      const long duration = digits ? ms.toInt() : 0;
      if (duration <= 0 || duration > 10800000L) {
        sendJsonMessage(400, false, "Invalid alarm sound duration.");
        return;
      }
      nextPresence.timerDurationMs = (uint32_t)duration;
      nextPresence.timerMedia.remove(durationTag);
    }
    if (!validTimerOutput(nextPresence)) {
      sendJsonMessage(400, false, "Timer alarm needs a valid media player and audio URL.");
      return;
    }
    presenceSettings.timerLocal = nextPresence.timerLocal;
    presenceSettings.timerLocalFile = nextPresence.timerLocalFile;
    presenceSettings.timerRemote = nextPresence.timerRemote;
    presenceSettings.timerRepeat = nextPresence.timerRepeat;
    presenceSettings.timerDurationMs = nextPresence.timerDurationMs;
    presenceSettings.timerQuiet = nextPresence.timerQuiet;
    presenceSettings.timerPlayer = nextPresence.timerPlayer;
    presenceSettings.timerMedia = nextPresence.timerMedia;
  }
  if (server.hasArg("timeFormat")) netSettings.use24h = server.arg("timeFormat") != "12";
  netSettings.dateFormat = dateStyle | (dateOrdinal ? 8 : 0);
  if (server.hasArg("timezone") || server.hasArg("timezoneMode")) {
    netSettings.timezoneIndex = mode == "auto" ? TZ_MODE_AUTO : TZ_MODE_MANUAL;
    strlcpy(netSettings.timezoneStr, rule.c_str(), sizeof(netSettings.timezoneStr));
  }
  saveSettings();
  configTzTime(netSettings.timezoneStr, "pool.ntp.org", "time.nist.gov");
  refreshBacklightControl();
  deckPresenceApply(); // refresh the alarm player's state subscription
  sendJsonMessage(200, true, "Date & time settings applied.");
}


// Only explicitly selected, known retired namespaces may be cleaned.
static bool legacySettingsMigrated() {
  nvs_handle_t handle;
  if (nvs_open("touchdeck", NVS_READONLY, &handle) != ESP_OK) return false;
  uint8_t marker = 0;
  const bool done = nvs_get_u8(handle, "migrated_v1", &marker) == ESP_OK && marker == 1;
  nvs_close(handle);
  return done;
}
static bool legacyPrinterRetired() {
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
  return false;
#else
  return true;
#endif
}
static bool nvsCleanupAllowed(const String& name) {
  // The Guition touch driver loads its controller firmware from jc8012.
  // Never erase this namespace, including when NVS is almost full.
  if (name == "jc8012" || name == "p4dma") return false;
  return (name == "bedroomdeck" && legacySettingsMigrated()) ||
         (name == "officebambu" && legacyPrinterRetired());
}
static void handleNvsStatus() {
  nvs_stats_t stats = {};
  if (nvs_get_stats(nullptr, &stats) != ESP_OK) {
    sendJsonMessage(500, false, "Could not read NVS statistics.");
    return;
  }
  JsonDocument doc;
  doc["used"] = stats.used_entries;
  doc["free"] = stats.free_entries;
  doc["available"] = stats.available_entries;
  doc["reserved"] = stats.free_entries >= stats.available_entries ?
      stats.free_entries - stats.available_entries : 0;
  doc["total"] = stats.total_entries;
  doc["namespaceCount"] = stats.namespace_count;
  doc["migrationComplete"] = legacySettingsMigrated();
  doc["portableSettings"] = portableSettingsStatus();
  JsonObject spaces = doc["namespaces"].to<JsonObject>();
  nvs_iterator_t it = nullptr;
  esp_err_t err = nvs_entry_find("nvs", nullptr, NVS_TYPE_ANY, &it);
  while (err == ESP_OK) {
    nvs_entry_info_t info{};
    nvs_entry_info(it, &info);
    if (!spaces[info.namespace_name].is<JsonObject>()) {
      nvs_handle_t handle;
      size_t entries = 0;
      if (nvs_open(info.namespace_name, NVS_READONLY, &handle) == ESP_OK) {
        const esp_err_t count = nvs_get_used_entry_count(handle, &entries);
        nvs_close(handle);
        if (count == ESP_OK) {
          JsonObject item = spaces[info.namespace_name].to<JsonObject>();
          item["entries"] = entries;
          item["cleanupAllowed"] = entries > 0 && nvsCleanupAllowed(info.namespace_name);
        }
      }
    }
    err = nvs_entry_next(&it);
  }
  nvs_release_iterator(it);
  if (err != ESP_ERR_NVS_NOT_FOUND) {
    sendJsonMessage(500, false, "Could not enumerate NVS namespaces.");
    return;
  }
  String output;
  serializeJson(doc, output);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", output);
}
// Read-only key metadata. Bound each response; don't read or return values.
static void handleNvsKeys() {
  const String name = server.arg("namespace");
  const String rawOffset = server.arg("offset");
  if (!name.length() || name.length() > 15 || rawOffset.length() > 4) {
    sendJsonMessage(400, false, "Invalid namespace or page.");
    return;
  }
  for (size_t i = 0; i < rawOffset.length(); ++i) {
    if (rawOffset[i] < '0' || rawOffset[i] > '9') {
      sendJsonMessage(400, false, "Invalid page."); return;
    }
  }
  const unsigned offset = rawOffset.toInt();
  constexpr unsigned limit = 24;
  nvs_handle_t handle;
  esp_err_t err = nvs_open(name.c_str(), NVS_READONLY, &handle);
  if (err != ESP_OK) {
    sendJsonMessage(err == ESP_ERR_NVS_NOT_FOUND ? 404 : 500, false, "Namespace unavailable.");
    return;
  }
  JsonDocument doc;
  doc["namespace"] = name;
  doc["offset"] = offset;
  doc["limit"] = limit;
  JsonArray keys = doc["keys"].to<JsonArray>();
  unsigned index = 0;
  nvs_iterator_t it = nullptr;
  err = nvs_entry_find("nvs", name.c_str(), NVS_TYPE_ANY, &it);
  while (err == ESP_OK && index < offset + limit) {
    nvs_entry_info_t info{};
    if (nvs_entry_info(it, &info) != ESP_OK) { err = ESP_FAIL; break; }
    if (index++ >= offset) {
      const char* type = "unknown";
      size_t bytes = 0;
      bool known = true;
      switch (info.type) {
        case NVS_TYPE_U8: type = "u8"; bytes = 1; break;
        case NVS_TYPE_I8: type = "i8"; bytes = 1; break;
        case NVS_TYPE_U16: type = "u16"; bytes = 2; break;
        case NVS_TYPE_I16: type = "i16"; bytes = 2; break;
        case NVS_TYPE_U32: type = "u32"; bytes = 4; break;
        case NVS_TYPE_I32: type = "i32"; bytes = 4; break;
        case NVS_TYPE_U64: type = "u64"; bytes = 8; break;
        case NVS_TYPE_I64: type = "i64"; bytes = 8; break;
        // Only query lengths; never allocate/read the stored data.
        // String length includes its terminating NUL.
        case NVS_TYPE_STR: type = "string";
          known = nvs_get_str(handle, info.key, nullptr, &bytes) == ESP_OK; break;
        case NVS_TYPE_BLOB: type = "blob";
          known = nvs_get_blob(handle, info.key, nullptr, &bytes) == ESP_OK; break;
        default: known = false; break;
      }
      JsonObject key = keys.add<JsonObject>();
      key["key"] = info.key;
      key["type"] = type;
      if (known) key["bytes"] = bytes;
      key["protected"] = true; // No individual-key deletion API.
      if (name == "jc8012" && strcmp(info.key, "gsl3680fw") == 0)
        key["purpose"] = "Touchscreen controller firmware - required for touch";
    }
    err = nvs_entry_next(&it);
  }
  doc["more"] = err == ESP_OK;
  nvs_release_iterator(it);
  nvs_close(handle);
  if ((err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) || doc.overflowed()) {
    sendJsonMessage(500, false, "Could not inspect namespace.");
    return;
  }
  String output;
  serializeJson(doc, output);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", output);
}

static void handleNvsPortableMigration() {
  const String action = server.arg("action");
  if (server.header("X-Tactula-Cleanup") != "1" ||
      (action != "prepare" && action != "restore") || server.arg("confirmation") != action) {
    sendJsonMessage(400, false, "Migration confirmation is missing."); return;
  }
  const auto update = firmwareUpdate::snapshot();
  esp_ota_img_states_t state;
  if (otaInProgress || restartAt || update.downloading || update.staged || update.remoteInstalling ||
      (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
       (state == ESP_OTA_IMG_NEW || state == ESP_OTA_IMG_PENDING_VERIFY ||
        state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED))
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
      || deck::extensionBusy() || deck::extensionTransitioning()
#endif
      ) {
    sendJsonMessage(409, false, "Finish firmware/extension verification first."); return;
  }
  String error;
  const bool prepare = action == "prepare";
  const bool ok = prepare ? preparePortableSettings(error) : restorePortableSettings(error);
  if (!ok) { sendJsonMessage(500, false, error.c_str()); return; }
  sendJsonMessage(200, true, prepare ?
    "Settings file verified. Restarting; cleanup will run automatically after a healthy boot." :
    "All migrated values restored to NVS and verified. Automatic migration paused. Restarting.", true);
  scheduleRestart(1500);
}

static void handleNvsCleanup() {
  const String name = server.arg("namespace");
  // A custom header prevents a cross-origin HTML form from invoking cleanup
  // even when the local portal password cannot yet be enabled.
  if (server.header("X-Tactula-Cleanup") != "1" ||
      server.arg("confirmation") != name || !nvsCleanupAllowed(name)) {
    sendJsonMessage(400, false, "Cleanup is not permitted or confirmation is missing.");
    return;
  }
  esp_ota_img_states_t state;
  if (otaInProgress || restartAt ||
      (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
       (state == ESP_OTA_IMG_NEW || state == ESP_OTA_IMG_PENDING_VERIFY ||
        state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED))) {
    sendJsonMessage(409, false, "Finish firmware verification before cleaning storage.");
    return;
  }
  // Open existing namespaces only. Never clear the partition or active settings.
  nvs_handle_t handle;
  esp_err_t err = nvs_open(name.c_str(), NVS_READONLY, &handle);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    sendJsonMessage(200, true, "Nothing to clean.");
    return;
  }
  if (err == ESP_OK) {
    nvs_close(handle);
    err = nvs_open(name.c_str(), NVS_READWRITE, &handle);
    if (err == ESP_OK) {
      err = nvs_erase_all(handle);
      if (err == ESP_OK) err = nvs_commit(handle);
      nvs_close(handle);
    }
  }
  debugSerial.printf("NVS cleanup: %s: %s\n", name.c_str(), esp_err_to_name(err));
  if (err != ESP_OK) {
    sendJsonMessage(500, false, "Cleanup failed; check debug logs.");
    return;
  }
  sendJsonMessage(200, true, "Retired settings cleared. Refresh storage before retrying the failed operation.");
}


static void handleFactoryReset() {
  if (server.arg("confirmation") != "RESET") {
    sendJsonMessage(400, false, "Type RESET to confirm the factory reset.");
    return;
  }
  // The icon font stays: a public download, not a setting.
  if (!factoryResetSettings() || !deck::deckFsWipe(deck::iconsPath())) {
    sendJsonMessage(500, false, "Could not erase the stored configuration.");
    return;
  }
  sendJsonMessage(200, true,
                  "Factory reset complete. Restarting in setup mode.", true);
  scheduleRestart(1800, true);
}

static void handleSaveNetwork() {
  String ssid = server.arg("ssid");
  ssid.trim();
  if (ssid.length() == 0 || ssid.length() > 32) {
    sendJsonMessage(400, false, "WiFi network name must be 1 to 32 characters.");
    return;
  }

  NetworkSettings next = netSettings;
  next.useDHCP = server.arg("ipMode") != "static";
  next.mdnsEnabled = server.hasArg("mdns");
  next.showIPAtStartup = server.hasArg("showIp");
  if (server.hasArg("hostname"))
    sanitizeHostname(server.arg("hostname").c_str(), next.hostname, sizeof(next.hostname));

  if (!next.useDHCP) {
    String ip = server.arg("staticIp"); ip.trim();
    String gateway = server.arg("gateway"); gateway.trim();
    String subnet = server.arg("subnet"); subnet.trim();
    String dns = server.arg("dns"); dns.trim();
    if (!validIp(ip) || !validIp(gateway) || !validIp(subnet) || !validIp(dns, true)) {
      sendJsonMessage(400, false, "Enter valid IPv4 values for the static network configuration.");
      return;
    }
    strlcpy(next.staticIP, ip.c_str(), sizeof(next.staticIP));
    strlcpy(next.gateway, gateway.c_str(), sizeof(next.gateway));
    strlcpy(next.subnet, subnet.c_str(), sizeof(next.subnet));
    strlcpy(next.dns, dns.c_str(), sizeof(next.dns));
  }

  strlcpy(wifiSSID, ssid.c_str(), sizeof(wifiSSID));
  if (server.hasArg("pass") && server.arg("pass").length() > 0)
    strlcpy(wifiPass, server.arg("pass").c_str(), sizeof(wifiPass));
  netSettings = next;
  saveSettings();
  sendJsonMessage(200, true, "Network settings saved. Device is restarting.", true);
  scheduleRestart(1500);
}

static void handleSaveWifiLegacy() {
  String ssid = server.arg("ssid");
  ssid.trim();
  if (ssid.length() == 0 || ssid.length() > 32) {
    sendJsonMessage(400, false, "WiFi network name must be 1 to 32 characters.");
    return;
  }
  strlcpy(wifiSSID, ssid.c_str(), sizeof(wifiSSID));
  if (server.hasArg("pass") && server.arg("pass").length() > 0)
    strlcpy(wifiPass, server.arg("pass").c_str(), sizeof(wifiPass));
  const String detected = server.arg("detectedTimezone");
  if (netSettings.timezoneIndex == TZ_MODE_AUTO && !netSettings.timezoneStr[0] &&
      validTimezoneRule(detected))
    strlcpy(netSettings.timezoneStr, detected.c_str(), sizeof(netSettings.timezoneStr));
  saveSettings();
  sendJsonMessage(200, true, "WiFi settings saved. Device is restarting.", true);
  scheduleRestart(1500);
}

static const char* screenName(ScreenState s) {
  switch (s) {
    case SCREEN_SPLASH:          return "splash";
    case SCREEN_AP_MODE:         return "wifi_setup";
    case SCREEN_CONNECTING_WIFI: return "connecting";
    case SCREEN_WIFI_CONNECTED:  return "connected";
    case SCREEN_OTA_UPDATE:      return "ota";
    default:                     return "deck";
  }
}

static void handleApiStatus() {
  JsonDocument doc;
  doc["product"] = PRODUCT_NAME;
  doc["version"] = FW_VERSION;
  doc["board"]   = BOARD_VARIANT;
  doc["ip"]      = WiFi.localIP().toString();
  doc["screen"]  = screenName(getScreenState());
  doc["ha_link"] = deck::haLinkName(deck::haLink());
  doc["ha_url"] = deck::haUrl();  // configured address only; token remains private
  doc["backlight"] = currentBacklightLevel();
  doc["night_active"] = nightBrightnessActive();
  doc["night_wake"] = nightWakeActive();
  doc["time_valid"] = backlightTimeValid();
  doc["manual_display_off"] = manualDisplayOff();
  deckPresenceJson(doc["presence"].to<JsonObject>());
  mqttStatusJson(doc["mqtt"].to<JsonObject>());
  doc["led_enabled"] = ledSettings.enabled != 0;
  doc["led_pin_valid"] = ledPinValid();
  doc["led_duty"] = ledCurrentDuty();
  doc["led_night"] = ledNightActive();
  doc["led_ha"] = ledHaLevel();  // -1 not linked, -2 on at the local level
  // Preserve the status schema; on P4 avoid repeated allocator walks.
  struct MemoryStatus {
    uint32_t at = 0;
    bool valid = false;
    size_t free_heap = 0;
    size_t max_block = 0;
    size_t internal_free = 0;
    size_t psram_free = 0;
    size_t values[2][4]{};
  };
#if defined(BOARD_IS_JC8012P4A1C)
  static MemoryStatus memory;
#else
  MemoryStatus memory;
#endif
  const uint32_t now = millis();
  if (!memory.valid || now - memory.at >= 15000U) {
    constexpr uint32_t INTERNAL_RAM_CAPS = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    constexpr uint32_t PSRAM_CAPS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    memory.free_heap = ESP.getFreeHeap();
    memory.max_block = ESP.getMaxAllocHeap();
    memory.internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    memory.psram_free = ESP.getFreePsram();
    memory.values[0][0] = heap_caps_get_total_size(INTERNAL_RAM_CAPS);
    memory.values[0][1] = heap_caps_get_free_size(INTERNAL_RAM_CAPS);
    memory.values[0][2] = heap_caps_get_largest_free_block(INTERNAL_RAM_CAPS);
    memory.values[0][3] = heap_caps_get_minimum_free_size(INTERNAL_RAM_CAPS);
    memory.values[1][0] = heap_caps_get_total_size(PSRAM_CAPS);
    memory.values[1][1] = heap_caps_get_free_size(PSRAM_CAPS);
    memory.values[1][2] = heap_caps_get_largest_free_block(PSRAM_CAPS);
    memory.values[1][3] = heap_caps_get_minimum_free_size(PSRAM_CAPS);
    memory.at = millis();
    memory.valid = true;
  }
  doc["free_heap"] = memory.free_heap;
  doc["max_block"] = memory.max_block;
  doc["internal_free"] = memory.internal_free;
  doc["psram_free"] = memory.psram_free;
  JsonObject mem = doc["memory"].to<JsonObject>();
  JsonObject internal = mem["internal"].to<JsonObject>();
  internal["total"] = memory.values[0][0];
  internal["free"] = memory.values[0][1];
  internal["largest_block"] = memory.values[0][2];
  internal["minimum_free"] = memory.values[0][3];
  JsonObject psram = mem["psram"].to<JsonObject>();
  psram["total"] = memory.values[1][0];
  psram["free"] = memory.values[1][1];
  psram["largest_block"] = memory.values[1][2];
  psram["minimum_free"] = memory.values[1][3];
  doc["reset_reason"] = resetReasonName();
  doc["last_crash"] = lastCrash();
  doc["wifi_disconnects"]     = wifiDisconnectCount();
  doc["wifi_weak_reconnects"] = wifiWeakReconnectCount();
  doc["wifi_last_disc_reason"] = wifiLastDisconnectReason();
  struct WifiStatus {
    uint32_t at = 0, disconnects = 0;
    bool valid = false, connected = false;
    String bssid;
    int32_t channel = 0, rssi = 0;
  };
#if defined(BOARD_IS_JC8012P4A1C)
  static WifiStatus wifi;
#else
  WifiStatus wifi;
#endif
  const bool connected = WiFi.status() == WL_CONNECTED;
  const uint32_t disconnects = wifiDisconnectCount();
  if (!wifi.valid || wifi.connected != connected || wifi.disconnects != disconnects ||
      now - wifi.at >= 10000U) {
    wifi.bssid = connected ? WiFi.BSSIDstr() : String("");
    wifi.channel = connected ? WiFi.channel() : 0;
    wifi.rssi = connected ? WiFi.RSSI() : 0;
    wifi.connected = connected;
    wifi.disconnects = disconnects;
    wifi.at = millis();
    wifi.valid = true;
  }
  doc["wifi_bssid"] = wifi.bssid;
  doc["wifi_channel"] = wifi.channel;
  doc["hostname"] = netSettings.hostname;
  doc["rssi"] = wifi.rssi;
  doc["uptime_seconds"] = millis() / 1000UL;
  doc["voice_module"] = agentModulePresent(); // legacy Companion/API clients
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  doc["native_menu_revision"]=deck::nativeMenuRevision();
  doc["native_autostart_recovery"]=deck::nativeAutostartRecovery();
#endif
#if defined(BOARD_IS_JC8012P4A1C)
  doc["p4_dma_mode"] = p4Board::dmaBootStatus();
  doc["p4_dma_live"] = p4Board::liveReloadActive();
#if !defined(BOARD_IS_WAVESHARE_7B) && defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  doc["extension_sha_software"] = deck::extensionSoftwareSha();
#endif
#endif
#if defined(BOARD_IS_WAVESHARE_7B)
  doc["waveshare_dma_live"] = p4Board::liveReloadActive();
  doc["waveshare_underrun_probe"] = p4Board::waveshareUnderrunProbe();
  doc["waveshare_observed_underruns"] = p4Board::scanoutUnderruns();
  doc["waveshare_handoff_timeouts"] = p4Board::waveshareHandoffTimeouts();
  doc["waveshare_reload_slow_bands"] = p4Board::waveshareReloadSlowBands();
  doc["waveshare_reload_copy_failures"] = p4Board::waveshareReloadCopyFailures();
#endif
  doc["ap_mode"] = isAPMode();
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// ---------------------------------------------------------------------------
//  Live frame (GET /screen_live.bmp)
//  Streams the framebuffer the deck pipeline last sent to the panel, i.e. what
//  is really on the glass. LVGL runs in this same loop task, so the buffer
//  cannot change while the handler streams it.
// ---------------------------------------------------------------------------
static void handleLiveScreenshot() {
  const uint16_t* fb = deck::panelLatestLvFrame();
  if (!fb) {
    server.send(503, "text/plain", "No frame yet");
    return;
  }
  const int w = deck::logicalW();
  const int h = deck::logicalH();
  const uint32_t rowBytes = ((uint32_t)w * 3 + 3) & ~3u;
  const uint32_t imgBytes = rowBytes * (uint32_t)h;
  const uint32_t fileBytes = 54 + imgBytes;
  uint8_t* row = (uint8_t*)malloc(rowBytes);
  if (!row) {
    server.send(503, "text/plain", "Not enough RAM for row buffer");
    return;
  }
  memset(row, 0, rowBytes);
  uint8_t hdr[54] = {0};
  hdr[0] = 'B'; hdr[1] = 'M';
  hdr[2] = fileBytes & 0xFF; hdr[3] = (fileBytes >> 8) & 0xFF;
  hdr[4] = (fileBytes >> 16) & 0xFF; hdr[5] = (fileBytes >> 24) & 0xFF;
  hdr[10] = 54;
  hdr[14] = 40;
  hdr[18] = w & 0xFF; hdr[19] = (w >> 8) & 0xFF;
  hdr[22] = h & 0xFF; hdr[23] = (h >> 8) & 0xFF;
  hdr[26] = 1;
  hdr[28] = 24;
  hdr[34] = imgBytes & 0xFF; hdr[35] = (imgBytes >> 8) & 0xFF;
  hdr[36] = (imgBytes >> 16) & 0xFF; hdr[37] = (imgBytes >> 24) & 0xFF;
  server.setContentLength(fileBytes);
  server.send(200, "image/bmp", "");
  WiFiClient client = server.client();
#if !defined(BOARD_IS_JC8012P4A1C)
  client.setNoDelay(true);
#endif
  const uint32_t started = millis();
#if defined(BOARD_IS_WAVESHARE_7B)
  constexpr uint32_t previewStallMs = 2000, previewChunkMs = 2500;
#elif defined(BOARD_IS_JC8012P4A1C)
  constexpr uint32_t previewStallMs = 500, previewChunkMs = 1500;
#else
  constexpr uint32_t previewStallMs = 2000, previewChunkMs = 2500;
#endif
  bool ok = writeClientAll(client, hdr, sizeof(hdr), previewStallMs, previewChunkMs);
  uint32_t completed = ok ? sizeof(hdr) : 0;
  for (int y = h - 1; y >= 0 && ok; y--) {
#if !defined(BOARD_IS_JC8012P4A1C) || defined(BOARD_IS_WAVESHARE_7B)
    if (millis() - started >= 10000) { ok = false; break; }
#endif
    const uint16_t* src = fb + (size_t)y * w;
    for (int x = 0; x < w; x++) {
      const uint16_t c = src[x];
      row[x * 3 + 0] = (uint8_t)(((c & 0x1F) * 255) / 31);
      row[x * 3 + 1] = (uint8_t)((((c >> 5) & 0x3F) * 255) / 63);
      row[x * 3 + 2] = (uint8_t)((((c >> 11) & 0x1F) * 255) / 31);
    }
    ok = writeClientAll(client, row, rowBytes, previewStallMs, previewChunkMs);
    if (ok) completed += rowBytes;
    esp_task_wdt_reset();
  }
  if (!ok) {
    debugSerial.printf("HTTP live screenshot transfer incomplete: completed chunks=%lu/%lu bytes in %lu ms\n",
                       (unsigned long)completed, (unsigned long)fileBytes, (unsigned long)(millis() - started));
    client.stop();
  }
  free(row);
}

// JPEG preview uses the same native little-endian RGB565 frame as BMP.
// Encode before sending headers so Content-Length is exact and failures can
// return a normal HTTP error. Keep the output and encoder state in PSRAM.
static void handleLiveJpeg() {
  const uint16_t* fb = deck::panelLatestLvFrame();
  const int w = deck::logicalW(), h = deck::logicalH();
  // Waveshare 1024x600 is aligned to 8 pixels but not 16. Use 4:4:4
  // with 8x8 MCUs there, preserving the exact frame dimensions and stride.
  const bool subsampled = (w % 16 == 0) && (h % 16 == 0);
  const int mcu = subsampled ? 16 : 8;
  if (!fb || w <= 0 || h <= 0 || (w % mcu) || (h % mcu)) {
    server.send(503, "text/plain", "JPEG frame unavailable");
    return;
  }
  const size_t capacity = (size_t)w * h * 2 + 4096;
  // Leave extra physical headroom for the encoder's final MCU before its
  // high-water check; only the declared capacity is available to the encoder.
  uint8_t* output = (uint8_t*)heap_caps_malloc(capacity + 4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  void* state = heap_caps_malloc(sizeof(JPEGENC), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!output || !state) {
    free(output);
    free(state);
    server.send(503, "text/plain", "Not enough PSRAM for JPEG");
    return;
  }
  JPEGENC* encoder = new (state) JPEGENC;
  JPEGENCODE position = {};
  const uint32_t started = millis();
  int rc = encoder->open(output, (int)capacity);
  if (rc == JPEGE_SUCCESS)
    rc = encoder->encodeBegin(&position, w, h, JPEGE_PIXEL_RGB565,
                              subsampled ? JPEGE_SUBSAMPLE_420 : JPEGE_SUBSAMPLE_444, JPEGE_Q_HIGH);
  for (int y = 0; y < h && rc == JPEGE_SUCCESS; y += mcu) {
    for (int x = 0; x < w && rc == JPEGE_SUCCESS; x += mcu) {
      // addMCU takes a non-const pointer but only reads the source pixels.
      rc = encoder->addMCU(&position, (uint8_t*)(fb + (size_t)y * w + x), w * 2);
    }
    esp_task_wdt_reset();
    delay(0);
  }
  const int bytes = rc == JPEGE_SUCCESS ? encoder->close() : 0;
  const int error = encoder->getLastError();
  encoder->~JPEGENC();
  free(state);
  const uint32_t encodeMs = millis() - started;
  if (rc != JPEGE_SUCCESS || error != JPEGE_SUCCESS || bytes < 4 ||
      (size_t)bytes > capacity || output[0] != 0xff || output[1] != 0xd8 ||
      output[bytes - 2] != 0xff || output[bytes - 1] != 0xd9) {
    debugSerial.printf("JPEG preview encode failed: rc=%d error=%d bytes=%d\n", rc, error, bytes);
    free(output);
    server.send(503, "text/plain", "JPEG encode failed");
    return;
  }

  server.setContentLength((size_t)bytes);
  server.send(200, "image/jpeg", "");
  WiFiClient client = server.client();
#if !defined(BOARD_IS_JC8012P4A1C)
  client.setNoDelay(true);
  constexpr uint32_t stallMs = 2000, chunkMs = 2500;
#elif defined(BOARD_IS_WAVESHARE_7B)
  constexpr uint32_t stallMs = 2000, chunkMs = 2500;
#else
  constexpr uint32_t stallMs = 500, chunkMs = 1500;
#endif
  const uint32_t transferStarted = millis();
  size_t offset = 0;
  while (offset < (size_t)bytes && millis() - transferStarted < 10000) {
    const size_t count = min((size_t)2048, (size_t)bytes - offset);
    if (!writeClientAll(client, output + offset, count, stallMs, chunkMs)) break;
    offset += count;
    esp_task_wdt_reset();
    delay(0);
  }
  free(output);
  if (offset != (size_t)bytes) {
    debugSerial.printf("HTTP JPEG preview incomplete: completed chunks=%u/%d\n",
                       (unsigned)offset, bytes);
    client.stop();
  }
  debugSerial.printf("JPEG preview: %dx%d, %d bytes, encode=%lu ms, send=%lu ms, complete=%d, internal free=%u\n",
                     w, h, bytes, (unsigned long)encodeMs,
                     (unsigned long)(millis() - transferStarted), offset == (size_t)bytes,
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

// POST /api/deck/swipe?dir=1|-1[&axis=v] - bench hook, one full page slide.
static void handleDeckSwipe() {
  const int dir = server.hasArg("dir") ? server.arg("dir").toInt() : 1;
  const bool ok = deckTestSwipe(dir, server.arg("axis") == "v");
  sendJsonMessage(ok ? 200 : 409, ok, ok ? "Swipe started" : "Swipe not possible now");
}

// --- Deck page and its API ----------------------------------------------------
// The Deck section of the portal; loaded by portal.js only when /api/config
// reports "deck". no-cache so a firmware update is picked up at once.
static void handleDeckJs() {
  streamAsset(WEB_DECK_JS, sizeof(WEB_DECK_JS), "application/javascript", "no-cache", true);
}

// Old address of the separate Deck page: the section now lives in the portal.
static void handleDeckPage() {
  server.sendHeader("Location", "/");
  server.send(302, "text/plain", "");
}

// Internal flash is LittleFS on the 3.4 MB "spiffs" data partition.
// Never auto-format at boot; a failed mount could contain recoverable data.
static void handleFlashStorageStatus() {
  const bool mounted = deck::deckFsReady();
  JsonDocument doc;
  doc["mounted"] = mounted;
  if (mounted) {
    doc["total"] = LittleFS.totalBytes();
    doc["used"] = LittleFS.usedBytes();
  }
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}

static void handleFlashStorageInitialize() {
  if (server.arg("confirmation") != "FORMAT INTERNAL FLASH") {
    sendJsonMessage(400, false, "Type FORMAT INTERNAL FLASH to confirm.");
    return;
  }
  if (deck::deckFsReady()) {
    sendJsonMessage(409, false, "Storage is already mounted. Existing files were not touched.");
    return;
  }
  String err;
  if (!deck::deckFsInitialize(err)) {
    sendJsonMessage(500, false, err.c_str());
    return;
  }
  sendJsonMessage(200, true, "Internal flash initialized. You can now save pages and tiles.");
}

// GET /api/deck -> {"source": "...", "deck": <deck.json>}
static void handleDeckGet() {
  String text;
  deck::deckConfigText(text);
  String out;
  out.reserve(text.length() + 48);
  out += "{\"source\":\"";
  out += "device";
  out += "\",\"header\":";
  out += deckHeaderVisible() ? "true" : "false";
  out += ",\"rotation\":";
  out += String(dispSettings.rotation);
  out += ",\"max_pages\":";
  out += String(deck::MAX_DECK_PAGES);
 #if defined(BOARD_IS_WAVESHARE_7B)
  out += ",\"grid_max_cols\":8,\"grid_max_rows\":6,\"display_landscape_width\":1024,\"display_landscape_height\":600";
#elif defined(BOARD_IS_JC8012P4A1C)
  out += ",\"grid_max_cols\":8,\"grid_max_rows\":6,\"display_landscape_width\":1280,\"display_landscape_height\":800";
#else
  out += ",\"grid_max_cols\":6,\"grid_max_rows\":6,\"display_landscape_width\":480,\"display_landscape_height\":320";
#endif
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
  out += ",\"bambu_available\":true";
#else
  out += ",\"bambu_available\":false";
#endif
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
  out += ",\"bambu_enabled\":";
  out += deck::officeBambuConfigured() ? "true" : "false";
#endif
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  out += ",\"legacy_climate\":false,\"legacy_media\":false";
#else
  out += ",\"legacy_climate\":true,\"legacy_media\":true";
#endif
  // ArduinoJson serializes JsonVariant/JsonDocument, not bare Arduino
  // Strings. Use a small JSON document to quote and escape these fields.
  JsonDocument runtime;
  runtime["source"] = deckBootConfigSource();
  runtime["error"] = deckBootConfigError();
  // ArduinoJson's String output replaces the destination rather than appending.
  // Serialize each field separately so we never erase the response prefix.
  String encodedSource;
  serializeJson(runtime["source"], encodedSource);
  out += ",\"runtime_source\":";
  out += encodedSource;
  String encodedError;
  serializeJson(runtime["error"], encodedError);
  out += ",\"runtime_error\":";
  out += encodedError;
  out += ",\"deck\":";
  out += text;
  out += "}";
  server.send(200, "application/json", out);
}

// POST /api/deck (JSON body) - validate, store, rebuild the pages.
static void handleDeckPost() {
  String err;
  if (!server.hasArg("plain")) {
    sendJsonMessage(400, false, "Empty body");
    return;
  }
  if (!deckApplyConfig(server.arg("plain"), err)) {
    sendJsonMessage(400, false, err.c_str());
    return;
  }
  sendJsonMessage(200, true, "Deck saved");
}

// GET /api/ha/status - never includes the token.
static void handleHaStatus() {
  JsonDocument doc;
  doc["url"] = deck::haUrl();
  doc["has_token"] = deck::haHasToken();
  doc["link"] = deck::haLinkName(deck::haLink());
  doc["error"] = deck::haLastError();
  doc["version"] = deck::haServerVersion();
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// POST /api/ha/config (url, token) - an empty token keeps the stored one.
static void handleHaConfig() {
  const String url = server.arg("url");
  if (!url.length()) {
    sendJsonMessage(400, false, "Address is required");
    return;
  }
  deck::haSetCredentials(url, server.arg("token"));
  sendJsonMessage(200, true, "Saved, connecting");
}

static void handleHaForget() {
  deck::haClearCredentials();
  sendJsonMessage(200, true, "Removed");
}

// GET /api/ha/entities[?refresh=1] - picker list.
// Fetch one small, signed sound catalogue page on explicit portal request.
static bool fetchCompanionSoundPage(const String& page, const String& host, const String& device,
                                    const String& key, String& body, String& error) {
  const String path = String("/api/v1/delivery/sounds/") + page;
  uint8_t random[16]; esp_fill_random(random, sizeof(random));
  const String nonce = companionCrypto::hex(random, sizeof(random));
  const String stamp = String((unsigned long)time(nullptr));
  const String label = "gallery-v1:" + device + ":" + stamp + ":" + nonce + ":GET:" + path;
  WiFiClient client;
  HTTPClient http;
  http.useHTTP10(true);
  http.setConnectTimeout(1000);
  http.setTimeout(1500);
  if (!http.begin(client, "http://" + host + ":9274" + path)) {
    error = "Companion connection failed."; return false;
  }
  const char* headers[] = {"X-Tactula-Digest", "X-Tactula-Proof"};
  http.collectHeaders(headers, 2);
  http.addHeader("X-Tactula-Device", device);
  http.addHeader("X-Tactula-Nonce", nonce);
  http.addHeader("X-Tactula-Time", stamp);
  http.addHeader("X-Tactula-Proof", companionCrypto::proof(key,label.c_str()));
  const int code = http.GET(), bytes = http.getSize();
  if (code != 200 || bytes <= 0 || bytes > 4096) {
    http.end(); error = "Sound catalogue unavailable. Check Companion version and delivery."; return false;
  }
  const String digest = http.header("X-Tactula-Digest");
  const String responseLabel = "gallery-response-v1:" + nonce + ":" + path + ":" + digest;
  if (!companionCrypto::verify(key,responseLabel.c_str(),http.header("X-Tactula-Proof"))) {
    http.end(); error = "Invalid Companion signature."; return false;
  }
  body = "";
  if (!body.reserve(bytes)) {
    http.end(); error = "Not enough memory."; return false;
  }
  auto* stream = http.getStreamPtr();
  uint8_t buf[512];
  size_t left = bytes;
  const uint32_t started = millis();
  while (left && millis()-started < 1500) {
    const int available = stream->available();
    if (available <= 0) { if (!http.connected()) break; delay(2); continue; }
    const size_t take = std::min(left,std::min(sizeof(buf),(size_t)available));
    const int n = stream->read(buf,take);
    if (n <= 0 || !body.concat((const char*)buf,(unsigned)n)) break;
    left -= n;
  }
  http.end();
  uint8_t hash[32];
  const auto* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  String currentHost, currentDevice, currentKey;
  if (left || body.length() != (unsigned)bytes || !md ||
      mbedtls_md(md,(const uint8_t*)body.c_str(),body.length(),hash) ||
      companionCrypto::hex(hash,sizeof(hash)) != digest ||
      !mqttCompanionGallery(currentHost,currentDevice,currentKey) ||
      currentKey != key || currentDevice != device || currentHost != host) {
    error = "Invalid or incomplete Companion catalogue."; return false;
  }
  return true;
}

// Fetch once at settings-save time, never on the wake-word/audio task.
static bool cacheCompanionVoice(const String& choice, String& err) {
  if (!choice.startsWith("companion:")) return true;
  if (!audioVoiceCompanionName(choice)) {err="Invalid Companion cue";return false;}
  if (audioVoiceCached(choice)) return true;
  String host,device,key;
  if (!mqttCompanionGallery(host,device,key)) {err="Pair with Companion first";return false;}
  const String path="/api/v1/delivery/voice-sounds/"+choice.substring(10);
  uint8_t random[16];esp_fill_random(random,sizeof(random));
  const String nonce=companionCrypto::hex(random,sizeof(random)),stamp=String((unsigned long)time(nullptr));
  const String label="gallery-v1:"+device+":"+stamp+":"+nonce+":GET:"+path;
  WiFiClient client; HTTPClient http;
  http.useHTTP10(true);http.setConnectTimeout(1000);http.setTimeout(6500);
  if (!http.begin(client,"http://"+host+":9274"+path)) {err="Companion unavailable";return false;}
  const char* headers[]={"X-Tactula-Digest","X-Tactula-Proof"};http.collectHeaders(headers,2);
  http.addHeader("X-Tactula-Device",device);http.addHeader("X-Tactula-Nonce",nonce);
  http.addHeader("X-Tactula-Time",stamp);http.addHeader("X-Tactula-Proof",companionCrypto::proof(key,label.c_str()));
  const int code=http.GET(),bytes=http.getSize();
  if (code!=200||bytes<=0||bytes>64000||bytes%2) {
    http.end();err="Companion cue unavailable (HTTP "+String(code)+"). Update Companion and choose a sound up to 2 seconds.";return false;
  }
  const String digest=http.header("X-Tactula-Digest"), responseLabel="gallery-response-v1:"+nonce+":"+path+":"+digest;
  if (!companionCrypto::verify(key,responseLabel.c_str(),http.header("X-Tactula-Proof"))) {
    http.end();err="Invalid Companion signature";return false;
  }
  auto* raw=(uint8_t*)heap_caps_malloc(bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if (!raw) {http.end();err="Not enough memory for voice cue";return false;}
  auto* stream=http.getStreamPtr();size_t got=0;const uint32_t started=millis();
  while (got<(size_t)bytes&&millis()-started<3000) {
    const int available=stream->available();
    if (available<=0) {if(!http.connected())break;delay(2);continue;}
    const int n=stream->read(raw+got,std::min((size_t)available,(size_t)bytes-got));
    if(n>0)got+=n;else break;
  }
  http.end();uint8_t hash[32];const auto* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  String currentHost,currentDevice,currentKey;
  const bool verified=got==(size_t)bytes&&md&&!mbedtls_md(md,raw,got,hash)&&
    companionCrypto::hex(hash,sizeof(hash))==digest&&mqttCompanionGallery(currentHost,currentDevice,currentKey)&&
    currentHost==host&&currentDevice==device&&currentKey==key;
  bool ok=false;
  if (verified) ok=audioVoiceCacheStore(choice,raw,got,err);
  else err="Incomplete or invalid Companion voice cue";
  heap_caps_free(raw);
  return ok;
}

struct SoundCatalogueResult {
  String device, key, host, error;
  JsonDocument data;
  bool ok = false;
};
static QueueHandle_t soundCatalogueQueue = nullptr;
static bool soundCatalogueBusy = false;
static uint32_t soundCatalogueAttempt = 0;
static String soundCatalogueDevice, soundCatalogueKey, soundCatalogueHost;
static void soundCatalogueWorker(void*) {
  auto* result = new (std::nothrow) SoundCatalogueResult;
  if (result) {
    if (mqttCompanionGallery(result->host, result->device, result->key)) {
      JsonArray all = result->data.to<JsonArray>();
      for (int page = 0; page < 9; ++page) {
        String body;
        if (!fetchCompanionSoundPage(String(page), result->host, result->device, result->key, body, result->error)) break;
        JsonDocument doc;
        if (deserializeJson(doc, body) || doc["version"].as<int>() != 1 ||
            doc["page"].as<int>() != page || !doc["sounds"].is<JsonArray>()) break;
        for (JsonObjectConst item : doc["sounds"].as<JsonArrayConst>()) {
          if (all.size() >= 100) break;
          all.add(item);
        }
        if (!doc["more"].as<bool>()) { result->ok = true; break; }
        vTaskDelay(1);
      }
    }
  }
  xQueueSend(soundCatalogueQueue, &result, portMAX_DELAY);
  vTaskDelete(nullptr);
}
static void soundCataloguePoll(bool force = false) {
  if (!soundCatalogueQueue) soundCatalogueQueue = xQueueCreate(1, sizeof(SoundCatalogueResult*));
  if (!soundCatalogueQueue) return;
  SoundCatalogueResult* result = nullptr;
  if (xQueueReceive(soundCatalogueQueue, &result, 0) == pdTRUE) {
    soundCatalogueBusy = false;
    String host, device, key;
    if (result && mqttCompanionGallery(host, device, key) && host == result->host &&
        device == result->device && key == result->key) {
      if (result->ok) audioCompanionReplace(result->data.as<JsonArrayConst>(), device, key);
      else audioCompanionClear();
    }
    delete result;
  }
  String host, device, key;
  if (!mqttCompanionGallery(host, device, key)) {
    audioCompanionClear();
    soundCatalogueDevice = ""; soundCatalogueKey = ""; soundCatalogueHost = "";
    return;
  }
  const bool changed = device != soundCatalogueDevice || key != soundCatalogueKey || host != soundCatalogueHost;
  if (changed) audioCompanionClear();
  if (soundCatalogueBusy || (!force && !changed && millis()-soundCatalogueAttempt < 60000)) return;
  soundCatalogueDevice = device; soundCatalogueKey = key; soundCatalogueHost = host;
  soundCatalogueAttempt = millis();
  soundCatalogueBusy = xTaskCreatePinnedToCore(soundCatalogueWorker, "audio_catalog", 8192, nullptr, 1, nullptr, 0) == pdPASS;
}
static void handleCompanionSounds() {
  const String page = server.arg("page");
  if (page.length() != 1 || page[0] < '0' || page[0] > '8') {
    sendJsonMessage(400, false, "Invalid sound catalogue page."); return;
  }
  String host, device, key, body, error;
  if (!mqttCompanionGallery(host, device, key)) {
    sendJsonMessage(409, false, "Waiting for paired Companion."); return;
  }
  if (!fetchCompanionSoundPage(page, host, device, key, body, error)) {
    sendJsonMessage(502, false, error.c_str()); return;
  }
  server.sendHeader("Cache-Control", "no-store");
  server.send(200,"application/json",body);
}
static void handleCompanionSoundRefresh() {
  soundCataloguePoll(true);
  sendJsonMessage(200, true, "Companion catalogue refresh requested.");
}

static void handleHaEntities() {
  String out, err;
  const bool refresh = server.arg("refresh") == "1";
#if defined(BOARD_IS_JC8012P4A1C)
  if (deck::wallOnSd()) {
    if (refresh && !deck::haRefreshSdEntityList(err)) {
      sendJsonMessage(502, false, err.c_str());
      return;
    }
    File f = deck::haOpenSdEntityList();
    // Read the pre-existing flash cache without allocating a full copy.
    if (!f && !refresh && deck::deckFsReady()) f = LittleFS.open(deck::haEntityListPath(), "r");
    if (f) {
      const size_t bytes = f.size();
      uint8_t chunk[2048];
      server.sendHeader("Cache-Control", "no-store");
      server.setContentLength(bytes);
      server.send(200, "application/json", "");
      WiFiClient client = server.client();
      // A large catalogue needs the same TCP backpressure tolerance as
      // portal assets, without extending the short timeout used by previews.
      constexpr uint32_t transferDeadlineMs = 20000;
      const uint32_t started = millis();
      size_t sentBytes = 0;
      const char* failure = "transfer deadline";
      while (sentBytes < bytes && millis() - started < transferDeadlineMs) {
        const size_t wanted = min(bytes - sentBytes, sizeof(chunk));
        const size_t got = f.read(chunk, wanted);
        if (got != wanted) { failure = "cache read"; break; }
        const uint32_t elapsed = millis() - started;
        if (elapsed >= transferDeadlineMs) break;
        const uint32_t chunkDeadline = min((uint32_t)5000, transferDeadlineMs - elapsed);
        size_t written = 0;
        const bool ok = writeClientAll(client, chunk, got, 3000, chunkDeadline, &written);
        sentBytes += written;
        if (!ok) { failure = "socket write"; break; }
        esp_task_wdt_reset();
        delay(0);
      }
      f.close();
      if (sentBytes != bytes) {
        debugSerial.printf("HA: entity catalogue transfer incomplete (%s, %u/%u bytes queued in %lu ms)\n",
                           failure, (unsigned)sentBytes, (unsigned)bytes,
                           (unsigned long)(millis() - started));
        client.stop();
      } else if (debugLogActive()) {
        debugSerial.printf("HA: entity catalogue streamed (%u bytes in %lu ms)\n",
                           (unsigned)sentBytes, (unsigned long)(millis() - started));
      }
      return;
    }
    if (refresh) {
      sendJsonMessage(500, false, "Refreshed entity catalogue could not be opened");
      return;
    }
  }
#else
  if (!refresh && deck::deckFsReady() && LittleFS.exists(deck::haEntityListPath())) {
    // Straight from flash: loading 160 KB into a String first took seconds.
    File f = LittleFS.open(deck::haEntityListPath(), "r");
    if (f) {
      f.setBufferSize(8192);  // over 4 KB: malloc puts it in PSRAM
      server.streamFile(f, "application/json");
      f.close();
      return;
    }
  }
#endif
  if (!deck::haFetchEntityList(out, refresh, err)) {
    sendJsonMessage(502, false, err.c_str());
    return;
  }
  server.send(200, "application/json", out);
}

// WebServer hands a non-form POST body to a route's upload callback too, where
// server.upload() is a null reference: upload callbacks bail out on those.
static bool multipartRequest() { return server.header("Content-Type").startsWith("multipart/form-data"); }

// --- Icon font (MDI TTF on LittleFS) ------------------------------------------
static const char* const ICONS_UPLOAD = "/mdi.ttf.up";
static File iconUpload;
static String iconError;

// GET /api/deck/icons -> {"loaded", "count", "size"}
static void handleIconsStatus() {
  JsonDocument doc;
  doc["loaded"] = deck::iconsReady();
  doc["count"] = deck::iconsCount();
  doc["size"] = deck::iconsFileSize();
  doc["chunk_size"] = 4096; // negotiated by the portal; legacy clients keep 8 KiB
  char crc[9];snprintf(crc,sizeof(crc),"%08lx",(unsigned long)deck::iconsFileCrc32());
  doc["crc32"]=crc;
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// GET /mdi.ttf - the loaded font for the portal's icon picker.
// The portal adds ?v=<size> so a new font gets a new URL.
static void handleIconsFont() {
  File f = deck::iconsReady() ? LittleFS.open(deck::iconsPath(), "r") : File();
  if (!f) {
    server.send(404, "text/plain", "No icon font");
    return;
  }
  // Portal downloads one bounded range per request, yielding back to the
  // dashboard between requests. Keep the legacy complete-font URL compatible.
  const bool independentChunk=server.hasArg("chunk");
  if(independentChunk&&server.hasArg("crc")){
    char crc[9];snprintf(crc,sizeof(crc),"%08lx",(unsigned long)deck::iconsFileCrc32());
    if(server.arg("crc")!=crc){server.send(409,"text/plain","Font changed");return;}
  }
  if(!independentChunk&&!server.hasArg("offset")){
    server.sendHeader("Cache-Control", "public, max-age=31536000, immutable");
    server.streamFile(f, "font/ttf");
    return;
  }
  const size_t size=f.size();
  const String offset=server.arg(independentChunk?"chunk":"offset");
  uint64_t first=0;
  bool valid=offset.length()>0&&offset.length()<=10;
  for(char ch:offset){if(ch<'0'||ch>'9'){valid=false;break;}first=first*10+ch-'0';}
  if(!valid||first>=size||!f.seek((size_t)first)){
    server.send(416,"text/plain","Invalid font offset");return;
  }
  // The old portal and offset API expect 8 KiB. New clients explicitly opt
  // into smaller chunks, which fit more readily in the TCP send window.
  const size_t chunkSize=(independentChunk&&server.arg("length")=="4096")?4096:8192;
  const size_t count=min(chunkSize,size-(size_t)first);
  // Read once, then make one bounded write. Do not retry indefinitely while
  // holding the UI task; the browser can retry an incomplete chunk.
  auto* buffer=(uint8_t*)heap_caps_malloc(count,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(!buffer){server.send(503,"text/plain","Font buffer unavailable");return;}
  const size_t got=f.read(buffer,count);f.close();
  if(got!=count){heap_caps_free(buffer);server.send(500,"text/plain","Cannot read font chunk");return;}
  // Do not let a malformed or stale chunk persist in the HTTP cache.
  // The portal verifies and retains the assembled font in memory instead.
  server.sendHeader("Cache-Control","no-store");
  // Each new-style URL represents one complete chunk, rather than a
  // partial HTTP representation. Keep old callers working.
  if(independentChunk){
    server.sendHeader("X-Tactula-Font-Offset",String((unsigned long)first));
    server.sendHeader("X-Tactula-Font-Size",String((unsigned long)size));
  }else server.sendHeader("Content-Range",String("bytes ")+(unsigned long)first+"-"+(unsigned long)(first+count-1)+"/"+(unsigned long)size);
  server.setContentLength(count);
  server.send(independentChunk?200:206,independentChunk?"application/octet-stream":"font/ttf","");
  WiFiClient client=server.client();
  // A transient full TCP send buffer is not a failed response. Still bound
  // the wait so the portal cannot monopolise the UI task indefinitely.
  const bool ok=writeClientAll(client,buffer,count,750,1500);
  heap_caps_free(buffer);
  if(!ok)client.stop();
}

// POST /api/deck/icons (multipart "font") - store, then load on finish.
static void handleIconsUpload() {
  if (!multipartRequest()) return;
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    iconError = "";
    if (!deck::deckFsReady()) {
      iconError = "file system not available";
      return;
    }
    LittleFS.remove(ICONS_UPLOAD);
    // Old font plus new one may not both fit; the pages read the old one, so
    // they lose their icons until the new font is in.
    if (LittleFS.totalBytes() - LittleFS.usedBytes() < 2 * 1024 * 1024) {
      deckReleaseIcons();
      LittleFS.remove(deck::iconsPath());
    }
    iconUpload = LittleFS.open(ICONS_UPLOAD, "w");
    if (!iconUpload) iconError = "cannot create the file";
  } else if (up.status == UPLOAD_FILE_WRITE) {
    esp_task_wdt_reset();  // one handleClient() pass for the whole upload
    if (iconUpload && iconUpload.write(up.buf, up.currentSize) != up.currentSize) {
      iconError = "flash full";
      iconUpload.close();
    }
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (iconUpload) iconUpload.close();
    if (up.status == UPLOAD_FILE_ABORTED) iconError = "upload aborted";
  }
}

static void handleIconsFinish() {
  String err = iconError;
  if (!err.length() && !deckInstallIcons(ICONS_UPLOAD, err) && !err.length()) err = "install failed";
  if (iconError.length()) LittleFS.remove(ICONS_UPLOAD);
  iconError = "";
  if (err.length()) {
    sendJsonMessage(400, false, err.c_str());
    return;
  }
  handleIconsStatus();
}

// Remove the MDI font without deleting any tile configuration. Release LVGL
// glyph/font references before deleting the LittleFS file; rebuild the pages
// with the normal built-in icon fallbacks afterwards.
static void handleIconsRemove() {
  if (!deck::deckFsReady()) {
    sendJsonMessage(503, false, "Internal flash storage unavailable");
    return;
  }
  const String path = deck::iconsPath();
  if (!LittleFS.exists(path)) {
    handleIconsStatus();
    return;
  }
  deckReleaseIcons();
  if (!LittleFS.remove(path)) {
    String error;
    deck::iconsLoad(path.c_str(), error);
    sendJsonMessage(500, false, "Could not remove the MDI font");
    return;
  }
  handleIconsStatus();
}

// --- Brand icons (CFF font and sorted names on microSD) -------------------------

static File brandUpload;
static String brandError;
static unsigned brandParts = 0, brandSeen = 0, brandComplete = 0, brandPart = 0;
static size_t brandBytes = 0;

static void handleBrandStatus() {
  JsonDocument doc;
  doc["sd"] = deck::wallOnSd();
  doc["loaded"] = deck::brandReady();
  doc["count"] = deck::brandCount();
  doc["size"] = deck::brandFileSize();
  doc["version"] = deck::brandVersion();  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

static void handleBrandFile(bool font) {
  File f = deck::wallOnSd() && deck::brandReady()
               ? deck::wallFs().open(font ? deck::brandFontPath() : deck::brandNamesPath(), "r") : File();
  if (!f) { server.send(404, "text/plain", "No brand icons"); return; }
  f.setBufferSize(128);
  server.sendHeader("Cache-Control", "public, max-age=31536000, immutable");
  server.streamFile(f, font ? "font/otf" : "text/plain");
  f.close();
}

static void brandUploadCleanup() {
  if (brandUpload) brandUpload.close();
  if (deck::wallOnSd()) {
    deck::wallFs().remove(deck::sdLayout().brandFontUpload);
    deck::wallFs().remove(deck::sdLayout().brandNamesUpload);
  }
  brandParts = brandSeen = brandComplete = brandPart = 0;
  brandBytes = 0;
  brandError = "";
}

static void handleBrandUpload() {
  if (!multipartRequest()) return;
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    if (brandParts == 0) {
      brandUploadCleanup();
      if (!deck::wallOnSd()) brandError = "brand icons need a microSD card";
      else {
        deck::wallFs().mkdir(deck::sdLayout().root);
        deck::wallFs().mkdir(deck::sdLayout().icons);
      }
    }
    brandParts++;
    brandPart = up.name == "font" ? 1 : up.name == "names" ? 2 : 0;
    brandBytes = 0;
    if (!brandPart || (brandSeen & brandPart) || brandParts > 2)
      brandError = "expected one font file and one names file";
    brandSeen |= brandPart;
    if (brandError.length()) return;
    brandUpload = deck::wallFs().open(brandPart == 1 ? deck::sdLayout().brandFontUpload : deck::sdLayout().brandNamesUpload, "w");
    if (brandUpload) brandUpload.setBufferSize(128);
    else brandError = "cannot create brand upload file";
  } else if (up.status == UPLOAD_FILE_WRITE) {
    esp_task_wdt_reset();
    if (brandError.length()) return;
    const size_t limit = brandPart == 1 ? deck::BRAND_MAX_FILE : deck::BRAND_MAX_NAMES;
    if (up.currentSize > limit - brandBytes) brandError = "brand file too big";
    else if (!brandUpload || brandUpload.write(up.buf, up.currentSize) != up.currentSize)
      brandError = "cannot write brand file (card full or unavailable)";
    else brandBytes += up.currentSize;
    if (brandError.length() && brandUpload) brandUpload.close();
  } else if (up.status == UPLOAD_FILE_END) {
    if (brandUpload) brandUpload.close();
    if (!brandBytes || brandBytes != up.totalSize) brandError = "incomplete brand upload";
    if (!brandError.length()) brandComplete |= brandPart;
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    brandUploadCleanup();
  }
}

static void handleBrandFinish() {
  String err = brandError;
  if (!deck::wallOnSd()) err = "brand icons need a microSD card";
  if (!err.length() && (!multipartRequest() || brandParts != 2 || brandComplete != 3))
    err = "expected one complete font file and one complete names file";
  if (!err.length() && !deckInstallBrand(deck::sdLayout().brandFontUpload, deck::sdLayout().brandNamesUpload, err) && !err.length())
    err = "brand install failed";
  brandUploadCleanup();
  if (err.length()) { sendJsonMessage(400, false, err.c_str()); return; }
  handleBrandStatus();
}

static void handleBrandRemove() {
  String err;
  if (!deckRemoveBrand(err)) { sendJsonMessage(400, false, err.c_str()); return; }
  handleBrandStatus();
}


// --- Bedroom PNG icons on microSD --------------------------------------------
// Fixed directory, strict filenames, bounded streaming; never accept paths.

static constexpr size_t BEDROOM_ICON_MAX = 512 * 1024;
static File bedroomIconUpload;
static String bedroomIconError;
static size_t bedroomIconBytes = 0;
static uint8_t bedroomIconHeader[24] = {};
static size_t bedroomIconHeaderLen = 0;
static bool bedroomIconComplete = false;
static unsigned bedroomIconParts = 0;

static bool bedroomIconName(const String& name) {
  if (name.length() < 8 || name.length() > 64 || !name.endsWith(".png")) return false;
  const int suffix = name.lastIndexOf('_');
  if (suffix < 1 || (name.substring(suffix) != "_on.png" && name.substring(suffix) != "_off.png")) return false;
  for (int i = 0; i < suffix; ++i) {
    const char c = name[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

static String bedroomIconPath(const String& name) {
  return deck::iconStoragePath(name);
}
static void bedroomIconCleanup() {
  if (bedroomIconUpload) bedroomIconUpload.close();
  if (deck::wallOnSd()) deck::wallFs().remove(deck::sdLayout().iconUpload);
  bedroomIconBytes = bedroomIconHeaderLen = bedroomIconParts = 0;
  bedroomIconComplete = false;
  bedroomIconError = "";
}
static const char* bedroomIconPngError(const String& name) {
  static const uint8_t signature[] = {137,80,78,71,13,10,26,10};
  if (bedroomIconHeaderLen < 24 || memcmp(bedroomIconHeader, signature, 8) != 0) return "invalid PNG header";
  // First chunk must be a 13-byte IHDR; width/height are big endian.
  if (bedroomIconHeader[8] != 0 || bedroomIconHeader[9] != 0 ||
      bedroomIconHeader[10] != 0 || bedroomIconHeader[11] != 13 ||
      memcmp(bedroomIconHeader + 12, "IHDR", 4) != 0) return "invalid PNG header";
  const uint32_t width = ((uint32_t)bedroomIconHeader[16] << 24) |
      ((uint32_t)bedroomIconHeader[17] << 16) |
      ((uint32_t)bedroomIconHeader[18] << 8) | bedroomIconHeader[19];
  const uint32_t height = ((uint32_t)bedroomIconHeader[20] << 24) |
      ((uint32_t)bedroomIconHeader[21] << 16) |
      ((uint32_t)bedroomIconHeader[22] << 8) | bedroomIconHeader[23];
  if (!width || !height) return "invalid PNG dimensions";
  // Animated weather packs use eight 64 px frames in one strip.
  if ((name.startsWith("wc_sky_") || name.startsWith("wc_outline_anim_")) && name.endsWith("_off.png") &&
      width == 512 && height == 64) return nullptr;
#if defined(BOARD_IS_JC8012P4A1C)
  if (name.startsWith("wc_sky_hd_") && name.endsWith("_off.png") &&
      width == 1280 && height == 160) return nullptr;
#endif
  if (width > 256 || height > 256) return "PNG dimensions must be 256x256 pixels or smaller";
  return nullptr;
}

// Store the index beside the SD galleries, not in LittleFS: a replacement
// card carries its own index. The JSON document is allocated in PSRAM and
// kept in memory so repeated editor/gallery visits need no SD I/O.

static constexpr size_t BEDROOM_ICON_INDEX_MAX = 256 * 1024;
static bool bedroomIconIndexReady = false;
static JsonDocument& bedroomIconIndex() {
  static JsonDocument doc(psramJson());
  return doc;
}

static bool bedroomIconReadIndex() {
  auto& index = bedroomIconIndex();
  index.clear();
  File file = deck::wallFs().open(deck::sdLayout().iconIndex, "r");
  if (!file || !file.size() || file.size() > BEDROOM_ICON_INDEX_MAX) return false;
  const auto error = deserializeJson(index, file);
  file.close();
  if (error || index.overflowed() || index["version"] != 2 || !index["files"].is<JsonArray>()) {
    index.clear();
    return false;
  }
  for (JsonObjectConst item : index["files"].as<JsonArrayConst>()) {
    const char* name = item["name"] | "";
    if (!bedroomIconName(name) || deck::weatherAssetName(name)) { index.clear(); return false; }
  }
  bedroomIconIndexReady = true;
  debugSerial.printf("Deck: PNG icon index loaded (%u names)\n", (unsigned)index["files"].size());
  return true;
}

// Invalidate the persisted index BEFORE changing the directory. A reset
// during upload/delete will therefore rebuild from the actual files rather
// than trust stale metadata. The RAM index is still available for updating.
static bool bedroomIconInvalidateIndexFile() {
  auto& fs = deck::wallFs();
  return !fs.exists(deck::sdLayout().iconIndex) || fs.remove(deck::sdLayout().iconIndex);
}

static bool bedroomIconWriteIndex() {
  auto& index = bedroomIconIndex();
  const size_t bytes = measureJson(index);
  if (!bedroomIconIndexReady || index.overflowed() || bytes > BEDROOM_ICON_INDEX_MAX) return false;
  auto& fs = deck::wallFs();
  if (!bedroomIconInvalidateIndexFile()) return false;
  fs.remove(deck::sdLayout().iconIndexTemp);
  File file = fs.open(deck::sdLayout().iconIndexTemp, "w");
  if (!file) return false;
  const size_t written = serializeJson(index, file);
  file.close();
  if (written != bytes || !fs.rename(deck::sdLayout().iconIndexTemp, deck::sdLayout().iconIndex)) {
    fs.remove(deck::sdLayout().iconIndexTemp);
    return false;
  }
  return true;
}

static bool bedroomIconRebuildIndex() {
  const uint32_t started = millis();
  auto& index = bedroomIconIndex();
  bedroomIconIndexReady = false;
  index.clear();
  if (!bedroomIconInvalidateIndexFile()) return false;
  index["version"] = 2;
  JsonArray files = index["files"].to<JsonArray>();
  const String path = String("/sd") + deck::sdCustomIconDir();
  DIR* dir = opendir(path.c_str());
  if (dir) {
    int readError = 0;
    while (true) {
      errno = 0;
      const struct dirent* entry = readdir(dir);
      if (!entry) { readError = errno; break; }
      if (!bedroomIconName(entry->d_name) || deck::weatherAssetName(entry->d_name)) continue;
      if (entry->d_type == DT_UNKNOWN) {
        const String filePath = path + "/" + entry->d_name;
        struct stat info {};
        if (stat(filePath.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) continue;
      } else if (entry->d_type != DT_REG) continue;
      files.add<JsonObject>()["name"] = String(entry->d_name);
    }
    closedir(dir);
    if (readError) { index.clear(); return false; }
  } else if (errno != ENOENT) {
    index.clear();
    return false;
  }
  if (index.overflowed()) { index.clear(); return false; }
  bedroomIconIndexReady = true;
  const bool persisted = bedroomIconWriteIndex();
  debugSerial.printf("Deck: PNG icon index rebuilt (%u names, %lu ms, persisted=%d)\n",
                     (unsigned)files.size(), (unsigned long)(millis() - started), persisted);
  return true;
}

static bool bedroomIconPrepareChange() {
  // When missing, don't scan on the upload path. The next list will build it.
  if (!bedroomIconIndexReady) bedroomIconReadIndex();
  return bedroomIconInvalidateIndexFile();
}

static void bedroomIconUpdateIndex(const String& name, bool added) {
  if (!bedroomIconIndexReady) return;
  auto& index = bedroomIconIndex();
  JsonArray files = index["files"].as<JsonArray>();
  bool found = false;
  for (size_t i = 0; i < files.size(); ++i) {
    if (name != (files[i]["name"] | "")) continue;
    found = true;
    if (!added) files.remove(i);
    break;
  }
  if (added && !found) files.add<JsonObject>()["name"] = name;
  if (index.overflowed()) {
    bedroomIconIndexReady = false;
    index.clear();
    return;
  }
  if (!bedroomIconWriteIndex())
    debugSerial.println("Deck: PNG icon index not persisted; will rebuild after restart");
}

static void handleBedroomIconList() {
  JsonDocument doc(psramJson());
#if defined(BOARD_IS_JC8012P4A1C)
  doc["skyconsHdFrameSize"] = 160;
#endif
  doc["mounted"] = deck::wallOnSd();
  JsonArray files = doc["files"].to<JsonArray>();
  if (!deck::wallOnSd()) {
    bedroomIconIndexReady = false;
    bedroomIconIndex().clear();
  } else if (server.arg("names") == "1") {
    const bool refresh = server.arg("refresh") == "1";
    if (refresh || (!bedroomIconIndexReady && !bedroomIconReadIndex())) {
      if (!bedroomIconRebuildIndex()) {
        sendJsonMessage(500, false, "Could not rebuild the icon index");
        return;
      }
    }
    for (JsonObjectConst item : bedroomIconIndex()["files"].as<JsonArrayConst>())
      files.add<JsonObject>()["name"] = item["name"].as<String>();
  } else {
    // Keep the original name + size response for existing API clients.
    File dir = deck::wallFs().open(deck::sdCustomIconDir());
    if (dir && dir.isDirectory()) {
      for (File file = dir.openNextFile(); file; file = dir.openNextFile()) {
        String name = file.name();
        const int slash = name.lastIndexOf('/');
        if (slash >= 0) name = name.substring(slash + 1);
        if (!file.isDirectory() && bedroomIconName(name) && !deck::weatherAssetName(name)) {
          JsonObject item = files.add<JsonObject>();
          item["name"] = name;
          item["size"] = file.size();
        }
        file.close();
      }
      dir.close();
    }
  }
  if (doc.overflowed()) {
    sendJsonMessage(503, false, "Not enough memory for the icon list");
    return;
  }
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}
static void handleBedroomIconFile() {
  const String name = server.arg("n");
  if (!deck::wallOnSd() || !bedroomIconName(name)) {
    sendJsonMessage(404, false, "icon not found");
    return;
  }
  File file = deck::wallFs().open(deck::iconReadPath(name), "r");
  if (!file || file.isDirectory()) {
    sendJsonMessage(404, false, "icon not found");
    return;
  }
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-Content-Type-Options", "nosniff");
  server.streamFile(file, "image/png");
  file.close();
}
static void handleBedroomIconUpload() {
  if (!multipartRequest()) return;
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    bedroomIconCleanup();
    bedroomIconParts++;
    if (!deck::wallOnSd()) bedroomIconError = "enable and mount the microSD card first";
    else if (!bedroomIconName(server.arg("n"))) bedroomIconError = "use lowercase name_on.png or name_off.png";
    else if (up.name != "icon") bedroomIconError = "expected a PNG file named icon";
    else {
      deck::wallFs().mkdir(deck::sdLayout().root);
      deck::wallFs().mkdir(deck::sdLayout().icons);
      const char* dir = deck::weatherAssetName(server.arg("n")) ? deck::sdLayout().weather : deck::sdCustomIconDir();
      if (!deck::wallFs().exists(dir) && !deck::wallFs().mkdir(dir))
        bedroomIconError = "cannot create icon folder";
      if (!bedroomIconError.length()) {
        bedroomIconUpload = deck::wallFs().open(deck::sdLayout().iconUpload, "w");
        if (!bedroomIconUpload) bedroomIconError = "cannot create temporary icon file";
      }
    }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    esp_task_wdt_reset();
    if (bedroomIconError.length()) return;
    if (up.currentSize > BEDROOM_ICON_MAX - bedroomIconBytes) {
      bedroomIconError = "PNG too large (512 KB maximum)";
      return;
    }
    for (size_t i = 0; i < up.currentSize && bedroomIconHeaderLen < sizeof(bedroomIconHeader); ++i)
      bedroomIconHeader[bedroomIconHeaderLen++] = up.buf[i];
    if (!bedroomIconUpload || bedroomIconUpload.write(up.buf, up.currentSize) != up.currentSize)
      bedroomIconError = "could not write icon to microSD card";
    else bedroomIconBytes += up.currentSize;
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (bedroomIconUpload) bedroomIconUpload.close();
    if (up.status == UPLOAD_FILE_ABORTED) bedroomIconError = "upload aborted";
    if (bedroomIconError.isEmpty()) {
      if (bedroomIconBytes != up.totalSize || bedroomIconBytes <= 32) {
        bedroomIconError = "incomplete PNG upload";
      } else if (const char* error = bedroomIconPngError(server.arg("n"))) {
        bedroomIconError = error;
      }
    }
    bedroomIconComplete = up.status == UPLOAD_FILE_END && bedroomIconError.isEmpty();
  }
}
static void handleBedroomIconFinish() {
  String err = bedroomIconError;
  const String name = server.arg("n");
  if (!err.length() && (!multipartRequest() || bedroomIconParts != 1 || !bedroomIconComplete))
    err = "expected one complete PNG upload";
  if (!err.length() && !bedroomIconName(name)) err = "invalid icon filename";
  bool indexPrepared = false;
  if (!err.length() && !deck::weatherAssetName(name)) {
    indexPrepared = bedroomIconPrepareChange();
    if (!indexPrepared) err = "could not invalidate icon index";
  }
  if (!err.length()) {
    // Preserve the old icon if committing the replacement fails.
    const String dest = bedroomIconPath(name);
    const String backup = dest + ".bak";
    deck::wallFs().remove(backup);
    const bool existed = deck::wallFs().exists(dest);
    if (existed && !deck::wallFs().rename(dest, backup)) err = "could not back up existing icon";
    if (!err.length() && !deck::wallFs().rename(deck::sdLayout().iconUpload, dest)) {
      if (existed) deck::wallFs().rename(backup, dest);
      err = "could not save icon";
    }
    if (!err.length()) deck::wallFs().remove(backup);
  }
  bedroomIconCleanup();
  if (err.length()) {
    if (indexPrepared) { bedroomIconIndexReady = false; bedroomIconIndex().clear(); }
    sendJsonMessage(400, false, err.c_str());
  } else {
    if (indexPrepared) bedroomIconUpdateIndex(name, true);
    deckBedroomIconsChanged(name);
    sendJsonMessage(200, true, "Icon uploaded; display refreshing.");
  }
}
static void handleBedroomIconDelete() {
  const String name = server.arg("n");
  if (!deck::wallOnSd()) sendJsonMessage(409, false, "microSD card is not mounted");
  else if (!bedroomIconName(name)) sendJsonMessage(400, false, "invalid filename");
  else if (deck::weatherAssetName(name)) sendJsonMessage(400, false, "managed weather pack asset");
  else if (!bedroomIconPrepareChange()) sendJsonMessage(500, false, "could not invalidate icon index");
  else if (!deck::wallFs().remove(bedroomIconPath(name))) {
    bedroomIconIndexReady = false; bedroomIconIndex().clear();
    sendJsonMessage(404, false, "icon not found");
  } else {
    bedroomIconUpdateIndex(name, false);
    deckBedroomIconsChanged(name);
    sendJsonMessage(200, true, "Icon deleted; display refreshing.");
  }
}

// --- Glass wallpaper galleries -----------------------------------------------
static const char* wallUploadPath() { return deck::wallTemp(false); }
static File wallUpload;
static String wallError;
static size_t wallBytes;
static unsigned wallParts;
static bool wallComplete;

static const char* wallFile(bool portrait) { return deck::wallPath(portrait ? 320 : 480, portrait ? 480 : 320); }

static bool wallOrientation(bool& portrait) {
  const String o = server.arg("o");
  if (o != "l" && o != "p") {
    sendJsonMessage(400, false, "invalid orientation");
    return false;
  }
  portrait = o == "p";
  return true;
}

static void handleWallStatus() {
  JsonDocument doc;
  const bool fs = deck::deckFsReady();
  doc["landscape"] = fs && LittleFS.exists(wallFile(false));
  doc["portrait"] = fs && LittleFS.exists(wallFile(true));
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

static bool wallApiDaily() {
  return server.hasArg("gallery") ? server.arg("gallery") == "d" : deck::wallSource() == 1;
}

static String wallApiRef(const String& name) {
  return deck::wallValidName(name) ? String(wallApiDaily() ? "d/" : "m/") + name : name;
}

static void handleWallsStatus() {
  bool p;
  if (!wallOrientation(p)) return;
  if (server.hasArg("gallery") && server.arg("gallery") != "m" && server.arg("gallery") != "d") {
    sendJsonMessage(400, false, "invalid gallery");
    return;
  }
  const bool daily = wallApiDaily();
  const size_t offset = std::max<long>(0, server.arg("offset").toInt());
  const size_t limit = server.hasArg("limit") ? constrain(server.arg("limit").toInt(), 1, 96) : 24;
  auto all = deck::wallListDir(deck::wallDir(p, daily));
  JsonDocument doc(psramJson());
  JsonArray files = doc["files"].to<JsonArray>();
  for (size_t i = offset; i < all.size() && i - offset < limit; i++) {
    JsonObject item = files.add<JsonObject>();
    item["n"] = deck::wallSource() == 2 ? String(daily ? "d/" : "m/") + all[i].name() : all[i].name();
    item["s"] = all[i].size;
    if (daily && dispSettings.wallSource == WALL_SOURCE_FEED)
      item["usage"] = deck::wallCompanionUsage(p, (uint32_t)all[i].id);
  }
  doc["count"] = all.size();
  doc["offset"] = offset;
  doc["limit"] = limit;
  doc["gallery"] = daily ? "d" : "m";
  doc["source"] = deck::wallSource();
  doc["current"] = deck::wallCurrent(p);
  doc["pinned"] = deck::wallPinned(p);
  doc["legacy"] = LittleFS.exists(wallFile(p));
  doc["free"] = deck::wallFreeBytes();
  doc["total"] = deck::wallTotalBytes();
  doc["sd"]["enabled"] = dispSettings.sdCard;
  doc["sd"]["mounted"] = deck::wallOnSd();
  doc["sd"]["error"] = deck::wallSdError();
  doc["sd"]["mode"] = deck::wallSdMode();
  doc["sd"]["root"] = deck::sdLayout().root;
  doc["sd"]["migration"] = deck::sdMigrationStatus();
  doc["sd"]["sdmmcError"] = deck::wallSdmmcError();
  doc["sd"]["log"] = deck::wallSdLog();
  doc["sd"]["format"] = deck::wallSdFormatResult();
  doc["sd"]["indexMs"] = deck::wallIndexMs();
  // Index copies on the card; on LittleFS each would be a directory scan.
  for (int orient = 0; orient < 2 && deck::wallOnSd(); orient++) {
    doc["sd"]["own"][orient] = deck::wallListDir(deck::wallDir(orient, false)).size();
    doc["sd"]["daily"][orient] = deck::wallListDir(deck::wallDir(orient, true)).size();
  }
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}

static void handleWallsFile() {
  bool p;
  if (!wallOrientation(p)) return;
  const String name = wallApiRef(server.arg("n"));
  if (!deck::wallValidRef(name)) {
    sendJsonMessage(400, false, "invalid file name");
    return;
  }
  File f = deck::wallFs().open(deck::wallGalleryPath(p, name), "r");
  if (!f) {
    sendJsonMessage(404, false, "picture not found");
    return;
  }
  server.sendHeader("Cache-Control", "public, max-age=3600");
  server.streamFile(f, "image/jpeg");
}

static void wallUploadCleanup() {
  if (wallUpload) wallUpload.close();
  deck::wallFs().remove(wallUploadPath());
}

// Free space plus the legacy picture a stored JPEG replaces. usedBytes() walks
// the whole file system, so uploads measure once, not per chunk.
static uint64_t wallRoom(bool portrait) {
  uint64_t room = deck::wallFreeBytes();
  if (deck::wallOnSd()) return room;
  File f = LittleFS.open(wallFile(portrait), "r");
  if (f) room += f.size();
  return room;
}
static uint64_t wallUploadRoom;

static void handleWallUpload() {
  if (!multipartRequest()) return;
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    if (wallParts++ == 0) {
      wallError = "";
      wallComplete = false;
      wallBytes = 0;
      const bool daily = server.arg("gallery") == "d";
      if (!deck::wallOnSd() && !deck::deckFsReady()) wallError = "file system not available";
      else if (daily && !deck::wallValidName(server.arg("n"))) wallError = "daily uploads need n=<8 hex>.jpg";
      else if (daily && deck::dailyRunning()) wallError = "the deck is downloading daily pictures";
      else if (!daily && deck::wallSource() == 1)
        wallError = "daily pictures are downloaded, switch to My pictures to add your own";
      else {
        wallUploadCleanup();
        wallUploadRoom = wallRoom(server.arg("o") == "p");
      }
    }
    if (wallParts != 1 || up.name != "wall") wallError = "expected one wall file";
    if (!wallError.length()) {
      wallUpload = deck::wallFs().open(wallUploadPath(), "w");
      if (!wallUpload) wallError = "cannot create the file";
    }
  } else if (up.status == UPLOAD_FILE_WRITE) {
    esp_task_wdt_reset();
    if (wallError.length() || !wallUpload) return;
    wallBytes += up.currentSize;
    if (wallBytes > deck::WALL_MAX_JPEG) wallError = "picture too large";
    else if (wallUploadRoom < deck::WALL_RESERVE + wallBytes) wallError = "flash full";
    else if (wallUpload.write(up.buf, up.currentSize) != up.currentSize) wallError = "flash full";
    if (wallError.length()) wallUploadCleanup();
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (wallUpload) wallUpload.close();
    wallComplete = up.status == UPLOAD_FILE_END && wallParts == 1 && !wallError.length();
    if (up.status == UPLOAD_FILE_ABORTED) {
      wallError = "upload aborted";
      wallUploadCleanup();
      wallParts = 0;
    }
  }
}

static void handleWallFinish() {
  String err = wallError;
  const bool complete = wallComplete && wallParts == 1 && multipartRequest();
  wallError = "";
  wallParts = 0;
  wallComplete = false;
  bool p;
  if (!wallOrientation(p)) { wallUploadCleanup(); return; }
  if (!complete && !err.length()) err = "expected one JPEG file";
  if (!err.length() && !deck::wallValidateJpeg(wallUploadPath(), p))
    err = p ? "expected a baseline 320x480 JPEG" : "expected a baseline 480x320 JPEG";
  if (!err.length() && wallRoom(p) < deck::WALL_RESERVE) err = "flash full";
  // Daily archive upload (PC download): keeps the URL-based name so the deck dedupes it.
  if (server.arg("gallery") == "d") {
    const String name = server.arg("n");
    const String path = String(deck::wallDir(p, true)) + "/" + name;
    const bool dup = deck::wallFs().exists(path);
    if (!err.length() && !dup) {
      deck::wallFs().mkdir(deck::wallRoot());
      deck::wallFs().mkdir(deck::wallDir(p, true));
      if (!deck::wallFs().rename(wallUploadPath(), path)) err = "could not store the picture";
      else {
        deck::wallIndexChanged(p, true, name);
        deck::dailyTrim(p);
        if (deck::wallSource() != 0) deck::wallGalleryChanged(p);
      }
    }
    wallUploadCleanup();
    if (err.length()) sendJsonMessage(400, false, err.c_str());
    else sendJsonMessage(200, true, dup ? "already there" : "stored");
    return;
  }
  auto files = deck::wallListDir(deck::wallDir(p, false));
  const uint32_t last = files.empty() ? 0 : strtoul(files.back().name().c_str(), nullptr, 16);
  if (!err.length() && last == UINT32_MAX) err = "file counter exhausted";
  char name[13];
  snprintf(name, sizeof(name), "%08lx.jpg", (unsigned long)(last + 1));
  if (!err.length()) {
    deck::wallCurrent(p);  // Capture the empty gallery before adding its first file.
    deck::wallFs().mkdir(deck::wallRoot());
    deck::wallFs().mkdir(deck::wallDir(p, false));
    if (!deck::wallOnSd()) LittleFS.remove(wallFile(p));
    const String path = String(deck::wallDir(p, false)) + "/" + name;
    if (!deck::wallFs().rename(wallUploadPath(), path)) err = "could not store the picture";
    else if (deck::wallFreeBytes() < deck::WALL_RESERVE) {
      deck::wallFs().remove(path);
      err = "flash full";
    }
  }
  if (err.length()) {
    wallUploadCleanup();
    sendJsonMessage(400, false, err.c_str());
    return;
  }
  deck::wallIndexChanged(p, false, name);
  deck::wallGalleryChanged(p);
  if (files.empty()) deck::wallRequest(p, deck::wallSource() == 2 ? "m/" + String(name) : String(name));
  const int index = server.arg("i").toInt(), count = server.arg("c").toInt();
  if (index > 0 && count >= index) {
    char toast[48];
    snprintf(toast, sizeof(toast), "Wallpaper %d/%d", index, count);
    deckToast(toast);
  }
  handleWallsStatus();
}

// Keep this separate from the multipart route so POST query arguments survive.
static void handleWallRemove() {
  bool p;
  if (!wallOrientation(p)) return;
  if (deck::deckFsReady()) LittleFS.remove(wallFile(p));
  if (deck::wallFiles(p).empty()) deck::wallRequest(p, "");
  handleWallStatus();
}

static void handleWallsDelete() {
  bool p;
  if (!wallOrientation(p)) return;
  const String names = server.arg("n");
  deck::WallVector<uint64_t> selected;
  if (names == "*") {
    for (const auto& f : deck::wallListDir(deck::wallDir(p, wallApiDaily())))
      selected.push_back((uint64_t)(uint32_t)f.id | (uint64_t)wallApiDaily() << 32);
  } else {
    int start = 0;
    do {
      const int comma = names.indexOf(',', start);
      const String name = wallApiRef(comma < 0 ? names.substring(start) : names.substring(start, comma));
      if (!deck::wallValidRef(name)) {
        sendJsonMessage(400, false, "invalid file name");
        return;
      }
      selected.push_back(deck::wallId(name));
      if (comma < 0) break;
      start = comma + 1;
    } while (true);
  }
  deck::wallCurrent(p);
  bool ok = true;
  const deck::WallFiles have[2] = {deck::wallListDir(deck::wallDir(p, false)),
                                   deck::wallListDir(deck::wallDir(p, true))};
  for (uint64_t id : selected) {
    const deck::WallFile file = {id, 0, 0};
    const String name = file.name();
    const bool daily = id >> 32;
    const auto& list = have[daily];
    const bool listed = std::any_of(list.begin(), list.end(), [id](const deck::WallFile& f) {
      return (uint32_t)f.id == (uint32_t)id;
    });
    if (listed) ok &= deck::wallRemoveFile(p, daily, name);
    esp_task_wdt_reset();
  }
  deck::wallGalleryChanged(p);
  if (!ok) { sendJsonMessage(500, false, "could not delete a picture"); return; }
  handleWallsStatus();
}

static void handleWallsShow() {
  bool p;
  if (!wallOrientation(p)) return;
  String name = wallApiRef(server.arg("n"));
  if (!deck::wallValidRef(name)) { sendJsonMessage(400, false, "invalid file name"); return; }
  if (deck::wallSource() != 2) {
    if ((name[0] == 'd') != (deck::wallSource() == 1)) {
      sendJsonMessage(400, false, "picture is outside the selected source");
      return;
    }
    name = name.substring(2);
  }
  if (!deck::wallFs().exists(deck::wallGalleryPath(p, name))) {
    sendJsonMessage(404, false, "picture not found");
    return;
  }
  if (dispSettings.wallSource == WALL_SOURCE_FEED && !(deck::wallCompanionUsage(p, (uint32_t)deck::wallId(name)) & 1)) {
    sendJsonMessage(400, false, "Picture is not assigned to dashboard wallpapers"); return;
  }
  if (!deck::wallPin(p, name)) { sendJsonMessage(500, false, "could not save pin"); return; }
  deck::wallRequest(p, name);
  sendJsonMessage(200, true, "Wallpaper queued.");
}

static void handleDailyRun() {
  if (deck::dailyRunning()) { sendJsonMessage(409, false, "Wallpaper download already running."); return; }
  if (dispSettings.wallSource == WALL_SOURCE_FEED) {
    String host, device, key;
    if (!mqttCompanionGallery(host, device, key)) {
      sendJsonMessage(409, false, "Waiting for authenticated Companion server announcement over MQTT."); return;
    }
  }
  if (!deck::dailyStart()) sendJsonMessage(409, false, "Cannot start: check Wi-Fi, clock sync and storage.");
  else sendJsonMessage(200, true, "Fetching wallpapers.");
}

static void handleDailyStatus() {
  JsonDocument doc(psramJson());
  deck::dailyStatus(doc.to<JsonObject>());
  String out;
  serializeJson(doc, out);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", out);
}

static void handleWallsNext() {
  if (!deck::wallNext((dispSettings.rotation & 1) == 0)) {
    sendJsonMessage(404, false, "gallery is empty");
    return;
  }
  sendJsonMessage(200, true, "Wallpaper queued.");
}

static void handleFrameGet() {
  JsonDocument doc;
  deckFrameJson(doc.to<JsonObject>());
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

static void handleFramePost() {
  const String op = server.arg("op");
  if (op != "enter" && op != "exit" && op != "next") {
    sendJsonMessage(400, false, "Expected enter, exit or next.");
    return;
  }
  if (!deckFrameCommand(op)) {
    sendJsonMessage(409, false, "Photo frame not available now.");
    return;
  }
  handleFrameGet();
}

#if defined(BOARD_IS_JC8012P4A1C)
static void handleP4DiagnosticsStatus() {
  p4Trace::poll(static_cast<uint32_t>(esp_timer_get_time()), true, false);
  const auto& p = p4Trace::faultPoll();
  JsonDocument doc;
  doc["mode"] = p4Trace::modeName();
  doc["lateFrames"] = p.totalLate;
  doc["underruns"] = p.totalUnderruns;
  doc["worstGapUs"] = p.worstGap;
  doc["lastFaultUs32"] = p.lastFaultUs;
  doc["elapsedMs"] = millis() - p.modeStartedMs;
  String response;
  serializeJson(doc, response);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", response);
}
static void handleP4DiagnosticsSave() {
  const String mode = server.arg("mode");
  if (mode == "verbose") p4Trace::setMode(p4Trace::Mode::Verbose);
  else if (mode == "faults") p4Trace::setMode(p4Trace::Mode::FaultsOnly);
  else if (mode == "silent") p4Trace::setMode(p4Trace::Mode::Silent);
  else if (mode != "" || server.arg("reset") != "1") {
    sendJsonMessage(400, false, "Expected verbose, faults or silent.");
    return;
  }
  if (server.arg("reset") == "1") p4Trace::resetCounters();
  handleP4DiagnosticsStatus();
}
static void handleDeckDmaLiveReload() {
  const bool started = deckBeginDisplayTest(DeckDisplayTest::DmaLiveReload);
  sendJsonMessage(started ? 200 : 409, started,
                  started ? "Live DMA reload active; staged band copies; reboot to exit." :
                  "Live DMA reload refused; close popups or check debug logs.");
}

static void handleDeckDmaReload() {
  const bool started = deckBeginDisplayTest(DeckDisplayTest::DmaReload);
  sendJsonMessage(started ? 200 : 409, started,
                  started ? "DMA auto-reload diagnostic active; reboot to exit." :
                  "DMA auto-reload diagnostic refused; check debug logs.");
}

static void handleDeckScanoutHold() {
  if (server.arg("mode") == "stop") {
    deckStopDisplayTest();
    sendJsonMessage(200, true, "Normal display operation requested.");
    return;
  }
  DeckDisplayTest test = DeckDisplayTest::Hold;
  const char* message = "Holding the current frame for 60 seconds.";
  if (server.arg("mode") == "dma-reload") {
    test = DeckDisplayTest::DmaReload;
    message = "Static DMA auto-reload active. Display is frozen intentionally; stop or reboot to exit.";
  } else if (server.arg("mode") == "snapshots") {
    test = DeckDisplayTest::WithoutSnapshots;
    message = "Background snapshots paused for 2 minutes.";
  } else if (server.arg("mode") == "render-only") {
    test = DeckDisplayTest::RenderOnly;
    message = "Rendering with the display held for 60 seconds.";
  } else if (server.arg("mode") == "cpu-scanout") {
    test = DeckDisplayTest::CpuScanout;
    message = "Copying live frames with the CPU for 2 minutes. Normal scanout resumes automatically.";
  } else if (server.arg("mode") == "partial-scanout") {
    test = DeckDisplayTest::PartialScanout;
    message = "Testing direct partial scanout for 60 seconds. Full-frame scanout resumes automatically.";
  } else if (server.arg("replay") == "1") {
    test = DeckDisplayTest::Replay;
    message = "Replaying the same frame for 60 seconds.";
  }
  const bool started = deckBeginDisplayTest(test);
  sendJsonMessage(started ? 200 : 409, started,
                  started ? message : "Finish the current test or close any pop-up and try again.");
}
#endif

// POST /api/deck/bench?n=5 - bench hook, time a render of the shown page.
static void handleDeckBench() {
  uint32_t avg = 0, mx = 0;
  if (!deckBenchRender(server.hasArg("n") ? server.arg("n").toInt() : 5, avg, mx)) {
    sendJsonMessage(409, false, "Not possible now");
    return;
  }
  server.send(200, "application/json", String("{\"avg_us\":") + avg + ",\"max_us\":" + mx + "}");
}

// POST /api/deck/prefs?header=0|1 - deck display preferences.
static void handleDeckPrefs() {
  if (server.hasArg("header")) deckSetHeader(server.arg("header") != "0");
  sendJsonMessage(200, true, "Saved");
}

// POST /api/deck/card?tile=<id> - bench hook, open a tile's detail card.
static void handleDeckCard() {
  const bool ok = deckTestCard(server.arg("tile"));
  sendJsonMessage(ok ? 200 : 404, ok, ok ? "Card open" : "No such tile");
}

// POST /api/deck/http-test, body = an "http" action object: queue it, answer
// {ticket}. GET ?ticket=N: {done, code, err, body}. POST ?sensor=1 tests a sensor GET.
static void handleHttpTestPost() {
  String err;
  deck::TileAction a;
  const String& body = server.arg("plain");
  if (!deck::deckActionParse(body.c_str(), body.length(), a, &err) || a.kind != deck::ACT_HTTP) {
    sendJsonMessage(400, false, err.length() ? err.c_str() : "Not an http action");
    return;
  }
  const bool sensor = server.arg("sensor") == "1";
  if (sensor && (a.method != "GET" || a.body.length())) {
    sendJsonMessage(400, false, "HTTP sensors use GET without a body");
    return;
  }
  const uint32_t t = deck::httpTestStart(a, sensor);
  if (!t) {
    sendJsonMessage(503, false, "Busy, try again");
    return;
  }
  server.send(200, "application/json", String("{\"ticket\":") + t + "}");
}

static void handleHttpTestGet() {
  int code = 0;
  String err;
  std::shared_ptr<char> body;
  JsonDocument doc(psramJson());
  doc["done"] = deck::httpTestResult((uint32_t)server.arg("ticket").toInt(), code, err, body);
  if (doc["done"]) {
    doc["code"] = code;
    doc["err"] = err;
    doc["body"] = body ? body.get() : "";
  }
  const size_t len = measureJson(doc);
  char* out = (char*)heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM);
  if (!out || doc.overflowed()) {
    heap_caps_free(out);
    sendJsonMessage(503, false, "No PSRAM for HTTP test result");
    return;
  }
  serializeJson(doc, out, len + 1);
  streamAsset(out, len, "application/json", "no-store");
  heap_caps_free(out);
}

// POST /api/deck/tap?tile=<id>[&hold=1] - bench hook, a tap or hold on a tile
// (runs its action, or opens the confirm card).
static void handleDeckTap() {
  const bool ok = deckTestTap(server.arg("tile"), server.arg("hold") == "1");
  sendJsonMessage(ok ? 200 : 404, ok, ok ? "Tapped" : "No such tile");
}

// POST /api/deck/slide?tile=<id>&pct=0..100 - bench hook, a slider tile drag
// ending at pct (sends it to HA like a real one).
static void handleDeckSlide() {
  const bool ok = deckTestSlide(server.arg("tile"), server.arg("pct").toInt());
  sendJsonMessage(ok ? 200 : 409, ok, ok ? "Sent" : "No such slider, or HA not connected");
}

// POST /api/deck/confirm?ok=1|0 - bench hook, answer the open confirm card.
static void handleDeckConfirm() {
  const bool ok = deckTestConfirm(server.arg("ok") == "1");
  sendJsonMessage(ok ? 200 : 409, ok, ok ? "OK" : "No confirm card open");
}

// POST /api/deck/edit?op=open|move|remove|done|cancel[&tile=<index>&x=&y=&w=&h=]
// - bench hook, drives the on-device edit mode. x, y, w, h in half cells.
static void handleDeckEdit() {
  const bool ok = deckTestEdit(server.arg("op"), server.arg("tile").toInt(), server.arg("x").toInt(),
                               server.arg("y").toInt(), server.arg("w").toInt(), server.arg("h").toInt());
  sendJsonMessage(ok ? 200 : 409, ok, ok ? "OK" : "Not possible now");
}

// POST /api/deck/panel?open=1|0 - bench hook, quick panel slide.
static void handleDeckPanel() {
  const bool open = !server.hasArg("open") || server.arg("open") != "0";
  const bool ok = deckTestPanel(open);
  sendJsonMessage(ok ? 200 : 409, ok, ok ? "Panel slide started" : "Panel slide not possible now");
}

// POST /api/deck/screen?state=splash|setup|connecting|connected|ota|deck
// [&done=&total=|&ok=1|&fail=msg][&shot=1] - bench hook for system screens.
static void handleDeckScreen() {
  const String st = server.arg("state");
  ScreenState s = SCREEN_DECK;
  if (st == "splash") s = SCREEN_SPLASH;
  else if (st == "setup") s = SCREEN_AP_MODE;
  else if (st == "connecting") s = SCREEN_CONNECTING_WIFI;
  else if (st == "connected") s = SCREEN_WIFI_CONNECTED;
  else if (st == "ota") s = SCREEN_OTA_UPDATE;
  setScreenState(s);
  displayTick();
  if (s == SCREEN_OTA_UPDATE) {
    if (server.hasArg("fail")) deck::sysOtaResult(false, server.arg("fail").c_str());
    else if (server.hasArg("ok")) deck::sysOtaResult(true, "");
    else deck::sysOtaProgress(server.arg("done").toInt(), server.arg("total").toInt());
  }
  // shot=1: answer with the frame at once, before loop() moves on from a boot screen.
  if (server.hasArg("shot")) {
    deckRefreshNow();
    delay(60);  // the flush task picks the frame up asynchronously
    handleLiveScreenshot();
    return;
  }
  sendJsonMessage(200, true, "Screen set");
}

// ---------------------------------------------------------------------------
//  OTA (multipart upload to /ota/upload)
// ---------------------------------------------------------------------------
// The whole upload runs inside one handleClient() pass, so the update screen
// is redrawn from here, a few times a second.
static ScreenState otaPrevScreen = SCREEN_DECK;
static uint32_t otaLastDrawMs = 0;
static uint32_t otaFailedAt = 0;

static void otaShowProgress(uint32_t done, bool force) {
  const uint32_t now = millis();
  if (!force && now - otaLastDrawMs < 150) return;
  otaLastDrawMs = now;
  // The request body is the firmware plus a few hundred bytes of multipart.
  const size_t total = server.clientContentLength();
  deck::sysOtaProgress(done, total > done ? (uint32_t)total : 0);
  deckRefreshNow();
  // Multipart uploads block the normal loop's backlight tick.
  updateBacklightControl();
}

static void otaFail(const String& message) {
  otaError = message;
  otaInProgress = false;
  debugSerial.printf("OTA: failed: %s\n", message.c_str());
  deck::sysOtaResult(false, message.c_str());
  deckRefreshNow();
  otaFailedAt = millis();
}

static bool otaSucceeded = false;  // this request carried a complete image

static void handleOtaUpload() {
  if (!multipartRequest()) return;
  HTTPUpload& upload = server.upload();

  if (upload.status == UPLOAD_FILE_START) {
    if (restartAt) {
      otaError = "The device is already restarting";
      return;
    }
    const auto verified = firmwareUpdate::snapshot();
    if (verified.remoteInstalling || verified.downloading || verified.staged) {
      otaFail(verified.staged
          ? "A verified firmware update is already staged; reboot or clear it first"
          : "A verified firmware download is already in progress");
      return;
    }
    otaError = "";
    otaInProgress = true;
    otaFirstChunk = true;
    otaImageHeaderBytes = 0;
    otaFailedAt = 0;
    if (getScreenState() != SCREEN_OTA_UPDATE) otaPrevScreen = getScreenState();
    setScreenState(SCREEN_OTA_UPDATE);
    deck::sysScreenRelayout();  // a retry right after a failure starts clean
    displayTick();
    updateBacklightControl();
    otaShowProgress(0, true);
    debugSerial.printf("OTA: start, file=%s\n", upload.filename.c_str());

    const esp_partition_t* running = esp_ota_get_running_partition();
    const esp_partition_t* partition = esp_ota_get_next_update_partition(running);
    if (!running || !partition || partition->address == running->address ||
        !esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr)) {
      otaFail("No inactive OTA app slot or OTA boot data partition found");
      return;
    }
    esp_ota_img_states_t runningState;
    if (esp_ota_get_state_partition(running, &runningState) == ESP_OK &&
        runningState == ESP_OTA_IMG_PENDING_VERIFY) {
      otaFail("Wait for the current firmware to finish boot validation before updating");
      return;
    }
    debugSerial.printf("OTA: running=%s at 0x%lx, target=%s at 0x%lx (%lu bytes)\n",
                       running->label, static_cast<unsigned long>(running->address),
                       partition->label, static_cast<unsigned long>(partition->address),
                       static_cast<unsigned long>(partition->size));
    if (!otaFlash::run([&]{ return Update.begin(partition->size); })) {
      otaFail("OTA begin failed: " + String(Update.errorString()));
      return;
    }
    if (server.hasHeader("X-MD5")) {
      String md5 = server.header("X-MD5");
      if (md5.length() == 32) Update.setMD5(md5.c_str());
    }

  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (!otaInProgress) return;
    // loop() cannot feed the task watchdog during the upload; feed it per chunk.
    esp_task_wdt_reset();
    size_t consumed = 0;
    if (otaFirstChunk) {
      // Multipart chunks can split the ESP and Tactula board headers.
      // Buffer the full prefix; no flash write occurs until it is checked.
      consumed = std::min<size_t>(upload.currentSize,
                                  sizeof(otaImageHeader) - otaImageHeaderBytes);
      memcpy(otaImageHeader + otaImageHeaderBytes, upload.buf, consumed);
      otaImageHeaderBytes += consumed;
      if (otaImageHeaderBytes < sizeof(otaImageHeader)) return;

      if (const char* error = firmwareBoard::validate(otaImageHeader, sizeof(otaImageHeader))) {
        otaFlash::run([&]{ return Update.abort(); });
        otaFail(error);
        return;
      }
      if (otaFlash::run([&]{ return Update.write(otaImageHeader, sizeof(otaImageHeader)); }) != sizeof(otaImageHeader)) {
        const String err = Update.errorString();
        otaFlash::run([&]{ return Update.abort(); });
        otaFail(err);
        return;
      }
      otaFirstChunk = false;
    }
    const size_t remaining = upload.currentSize - consumed;
    if (remaining && otaFlash::run([&]{ return Update.write(upload.buf + consumed, remaining); }) != remaining) {
      const String err = Update.errorString();
      otaFlash::run([&]{ return Update.abort(); });
      otaFail(err);
      return;
    }
    otaShowProgress(upload.totalSize, false);

  } else if (upload.status == UPLOAD_FILE_END) {
    if (!otaInProgress) return;
    if (otaFirstChunk) {
      otaFlash::run([&]{ return Update.abort(); });
      otaFail("Firmware image header missing or incomplete");
      return;
    }
    if (otaFlash::run([&]{ return Update.end(true); })) {
      debugSerial.printf("OTA: success, %u bytes\n", upload.totalSize);
      otaInProgress = false;
      otaSucceeded = true;
      deck::sysOtaResult(true, "");
      deckRefreshNow();
    } else {
      otaFail(Update.errorString());
    }

  } else if (upload.status == UPLOAD_FILE_ABORTED) {
    otaFlash::run([&]{ return Update.abort(); });
    otaFail("Upload aborted");
  }
}

static void handleOtaFinish() {
  if (!otaError.length() && !otaSucceeded) otaError = "No firmware file in the request";
  otaSucceeded = false;
  if (otaError.length() > 0) {
    JsonDocument doc;
    doc["status"] = "error";
    doc["message"] = otaError;
    String out;
    serializeJson(doc, out);
    server.send(400, "application/json", out);
    otaError = "";
    return;
  }
  server.send(200, "application/json",
    "{\"status\":\"ok\",\"message\":\"Update successful. Restarting...\"}");
  scheduleRestart(1500);
}

// ---------------------------------------------------------------------------
//  Captive portal
// ---------------------------------------------------------------------------
static void handleCaptiveDetect() {
  server.sendHeader("Cache-Control", "no-cache, no-store, must-revalidate");
  server.sendHeader("Location", "http://192.168.4.1/");
  server.send(302, "text/plain", "");
}

static void handleNotFound() {
  if (isAPMode()) {
    handleCaptiveDetect();
  } else {
    server.send(404, "text/plain", "Not Found");
  }
}

// ---------------------------------------------------------------------------
//  Init & handle
// ---------------------------------------------------------------------------

#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
// The printer's LAN access code stays in NVS, never exposed by GET.
static void handleOfficePrinterStatus() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", deck::officeBambuJson());
}

static void handleOfficePrinterSave() {
  String error;
  const bool enabled = server.arg("enabled") == "1";
  if (!deck::officeBambuSave(enabled, server.arg("source"), server.arg("address"),
                             server.arg("serial"), server.arg("code"), server.arg("display_name"), error,
                             server.hasArg("camera") ? server.arg("camera") : deck::officeBambuCamera(),
                             server.hasArg("camera_refresh") ? server.arg("camera_refresh").toInt() : deck::officeBambuCameraRefresh())) {
    server.send(400, "application/json", String("{\"error\":\"") + error + "\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

static void handleOfficePrinterLight() {
  if (!server.hasArg("on")) {
    server.send(400, "application/json", "{\"error\":\"missing on\"}");
    return;
  }
  const bool on = server.arg("on") == "1";
  const bool ok = deck::officeBambuLight(on);
  server.send(ok ? 200 : 409, "application/json",
              ok ? "{\"ok\":true}" : "{\"error\":\"printer offline\"}");
}

static void handleOfficePrinterDiscover() {
  String result, err;
  if (!deck::printersHaFind(result, err)) {
    server.send(503, "application/json", "{\"error\":\"Home Assistant printer discovery unavailable\"}");
    return;
  }
  server.send(200, "application/json", result);
}

#endif  // TOUCHDECK_FEATURE_BAMBU


static void handleUpdateStatus() {
  const auto st = firmwareUpdate::snapshot();
  JsonDocument doc;
  doc["current"] = FW_VERSION;
  doc["board"] = BOARD_VARIANT;
// Guition retains its historical OTA edition even with modular Bambu.
#if (defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)) || \
    (defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU)
  doc["edition"] = "bambu";
#else
  doc["edition"] = "standard";
#endif
  doc["checksEnabled"] = st.checksEnabled;
  doc["showBadge"] = st.showBadge;
  doc["checking"] = st.checking;
  doc["checkPending"] = st.checkPending;
  doc["autoDownload"] = st.autoDownload;
  doc["allowBeta"] = st.allowBeta;
  doc["allowTouchUpdates"] = st.allowTouchUpdates;
  doc["requireTouchPin"] = st.requireTouchPin;
  doc["firmwarePinConfigured"] = deckAuth::devicePinEnabled();
  doc["allowHaUpdates"] = st.allowHaUpdates;
  doc["remoteInstalling"] = st.remoteInstalling;
  doc["channel"] = st.allowBeta ? "beta" : "stable";
  doc["downloading"] = st.downloading;
  doc["staged"] = st.staged;
  doc["downloadedBytes"] = st.downloadedBytes;
  doc["totalBytes"] = st.totalBytes;
  doc["available"] = st.available && st.checksEnabled;
  doc["latest"] = st.available ? st.version : "";
  doc["error"] = st.error;
  // Detect missing dual-OTA partitions without changing bootloader, partition
  // table or the one-time P4 touch-controller firmware kept in NVS.
  const esp_partition_t* currentPartition = esp_ota_get_running_partition();
  const esp_partition_t* targetPartition = esp_ota_get_next_update_partition(currentPartition);
  const bool otaSupported = currentPartition && targetPartition &&
      currentPartition->address != targetPartition->address &&
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
  doc["otaSupported"] = otaSupported;
  doc["otaSlotBytes"] = otaSupported ? targetPartition->size : 0;
  doc["automaticInstallation"] = false; // background downloads never auto-install
  server.sendHeader("Cache-Control", "no-store");
  String output;
  serializeJson(doc, output);
  server.send(200, "application/json", output);
}

static void handleUpdateCheck() {
  firmwareUpdate::requestCheck();
  server.send(202, "application/json", "{\"ok\":true,\"message\":\"Update check requested\"}");
}

static void handleUpdateDownload() {
  const auto st = firmwareUpdate::snapshot();
  if (!st.available || st.downloading || st.staged || otaInProgress) {
    server.send(409, "application/json", "{\"error\":\"Update not ready for download\"}");
    return;
  }
  firmwareUpdate::requestDownload();
  server.send(202, "application/json", "{\"ok\":true,\"message\":\"Verified download requested\"}");
}

// The unauthenticated LAN portal may ask the person to confirm on the device,
// but cannot activate an OTA partition or initiate a reboot.
static void handleUpdateConfirmOnDevice() {
  if (otaInProgress || !firmwareUpdate::requestTouchConfirmation()) {
    server.send(409, "application/json",
                "{\"error\":\"No verified firmware is staged for confirmation\"}");
    return;
  }
  server.send(202, "application/json",
              "{\"ok\":true,\"message\":\"Confirm installation on the touchscreen\"}");
}

static void handleUpdatePreferences() {
  if (!server.hasArg("checksEnabled") || !server.hasArg("showBadge") ||
      !server.hasArg("autoDownload") || !server.hasArg("allowBeta")) {
    server.send(400, "application/json", "{\"error\":\"Missing preferences\"}");
    return;
  }
  const bool enabled = server.arg("checksEnabled") == "1";
  const bool badge = server.arg("showBadge") == "1";
  const bool autoDownload = server.arg("autoDownload") == "1";
  const bool beta = server.arg("allowBeta") == "1";
  const bool touch = server.hasArg("allowTouchUpdates") ? server.arg("allowTouchUpdates") == "1" : firmwareUpdate::snapshot().allowTouchUpdates;
  // Never change release channel while the OTA download is active.
  if (firmwareUpdate::snapshot().downloading) {
    server.send(409, "application/json",
                "{\"error\":\"Cannot change update preferences during a download\"}");
    return;
  }
  const bool haInstall = server.hasArg("allowHaUpdates") ? server.arg("allowHaUpdates") == "1" : firmwareUpdate::snapshot().allowHaUpdates;
  const bool requirePin = server.hasArg("requireTouchPin") ? server.arg("requireTouchPin") == "1" : firmwareUpdate::snapshot().requireTouchPin;
  if (server.hasArg("requireTouchPin") && server.arg("requireTouchPin") != "0" && server.arg("requireTouchPin") != "1") {
    server.send(400, "application/json", "{\"error\":\"Invalid firmware PIN preference\"}");
    return;
  }
  firmwareUpdate::setPreferences(enabled, badge, autoDownload, beta, touch, haInstall, requirePin);
  if (firmwareUpdate::snapshot().requireTouchPin != requirePin) {
    server.send(500, "application/json", "{\"error\":\"Could not save firmware PIN preference\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true}");
}

// Keep the portal, JSON API, screen preview, and upload callbacks behind one
// small authentication gate. Auth is OFF until a password has been configured.
static bool portalAuthorized(bool challenge = true) {
  if (!deckAuth::enabled() ||
      deckAuth::verifyBasicHeader(server.header("Authorization"))) return true;
  if (challenge) server.requestAuthentication(BASIC_AUTH, "tactula");
  return false;
}

static const char* traceHttpMethod(HTTPMethod method) {
  switch (method) {
    case HTTP_GET: return "GET";
    case HTTP_POST: return "POST";
    default: return "OTHER";
  }
}
static void tracedHttpHandler(const char* path, HTTPMethod method,
                              const WebServer::THandlerFunction& handler) {
  const uint32_t started = millis();
  bool allowed;
  {
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Auth, path, traceHttpMethod(method));
    allowed = portalAuthorized();
  }
  if (allowed) {
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Handler, path, traceHttpMethod(method));
    handler();
  }
  const uint32_t elapsed = millis() - started;
  if (debugLogActive() && elapsed >= 250)
    debugSerial.printf("Web: slow %s %s took %lu ms\n",
                       traceHttpMethod(method), path, (unsigned long)elapsed);
}
static void authOn(const char* path, HTTPMethod method,
                   WebServer::THandlerFunction handler) {
  server.on(path, method, [path, method, handler]() {
    tracedHttpHandler(path, method, handler);
  });
}

static void authOn(const char* path, HTTPMethod method,
                   WebServer::THandlerFunction handler,
                   WebServer::THandlerFunction uploader) {
  server.on(path, method,
            [path, method, handler]() { tracedHttpHandler(path, method, handler); },
            // Authenticate once when the multipart upload starts; repeating
            // PBKDF2 for every file chunk would stall the ESP32 display.
            [path, method, uploader, allowed = false]() mutable {
              p4Trace::HttpScope trace(p4Trace::HttpPhase::Upload, path, traceHttpMethod(method));
              HTTPUpload& up = server.upload();
              if (up.status == UPLOAD_FILE_START) {
                p4Trace::HttpScope auth(p4Trace::HttpPhase::Auth, path, traceHttpMethod(method));
                allowed = portalAuthorized(false);
              }
              if (allowed) uploader();
              if (up.status == UPLOAD_FILE_END ||
                  up.status == UPLOAD_FILE_ABORTED) allowed = false;
            });
}

static void handleAuthStatus() {
  JsonDocument doc;
  doc["enabled"] = deckAuth::enabled();
  doc["username"] = "admin";
  doc["devicePinEnabled"] = deckAuth::devicePinEnabled();
  doc["widgetPinEnabled"] = deckAuth::widgetPinEnabled();
  doc["editorPolicy"] = deckAuth::editorPolicy();
  doc["quickPolicy"] = deckAuth::quickPolicy();
  doc["lockSeconds"] = deckAuth::lockSeconds();
  doc["quickGraceSeconds"] = deckAuth::quickGraceSeconds();
  String output;
  serializeJson(doc, output);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", output);
}

static void handleAuthSave() {
  if (server.arg("action") == "set_dashboard_policy") {
    const String editor = server.arg("editorPolicy"), quick = server.arg("quickPolicy"), timeout = server.arg("lockSeconds");
    const String grace = server.hasArg("quickGraceSeconds") ? server.arg("quickGraceSeconds") : String(deckAuth::quickGraceSeconds());
    if ((grace != "0" && grace != "30" && grace != "60" && grace != "120" && grace != "300" && grace != "600") ||
        (editor != "0" && editor != "1" && editor != "2" && editor != "3") ||
        (quick != "1" && quick != "2" && quick != "3") ||
        (timeout != "0" && timeout != "30" && timeout != "60" && timeout != "120" &&
         timeout != "300" && timeout != "600" && timeout != "900" && timeout != "1800")) {
      sendJsonMessage(400, false, "Invalid dashboard security settings.");
      return;
    }
    if ((editor == "2" || quick == "2" || timeout != "0") && !deckAuth::widgetPinEnabled()) {
      sendJsonMessage(400, false, "Set a dashboard PIN first.");
      return;
    }
    if (!deckAuth::saveDashboardPolicy(editor.toInt(), quick.toInt(), timeout.toInt(), grace.toInt())) {
      sendJsonMessage(500, false, "Could not save dashboard security settings.");
      return;
    }
    sendJsonMessage(200, true, "Dashboard security saved.");
    return;
  }
  if (server.arg("action") == "set_widget_pin") {
    const String pin = server.arg("pin");
    if (!deckAuth::validDevicePin(pin.c_str()) || pin != server.arg("confirmPin")) {
      sendJsonMessage(400, false, "PIN must contain 4 to 8 digits and match confirmation.");
      return;
    }
    if (!deckAuth::setWidgetPin(pin.c_str())) {
      sendJsonMessage(500, false, "Could not save dashboard PIN.");
      return;
    }
    sendJsonMessage(200, true, "Dashboard PIN saved.");
    return;
  }
  if (server.arg("action") == "clear_widget_pin") {
    if (deckAuth::editorPolicy() == deckAuth::RequirePin || deckAuth::quickPolicy() == deckAuth::RequirePin || deckAuth::lockSeconds()) {
      sendJsonMessage(400, false, "Disable explicit PIN requirements and inactivity locking before removing the dashboard PIN.");
      return;
    }
    if (!deckAuth::clearWidgetPin()) {
      sendJsonMessage(500, false, "Could not remove dashboard PIN.");
      return;
    }
    sendJsonMessage(200, true, "Dashboard PIN removed.");
    return;
  }
  if (server.arg("action") == "set_device_pin") {
    const String pin = server.arg("pin");
    if (!deckAuth::validDevicePin(pin.c_str()) || pin != server.arg("confirmPin")) {
      sendJsonMessage(400, false, "PIN must contain 4 to 8 digits and match confirmation.");
      return;
    }
    if (!deckAuth::setDevicePin(pin.c_str())) {
      sendJsonMessage(500, false, "Could not save device PIN.");
      return;
    }
    sendJsonMessage(200, true, "Device PIN saved.");
    return;
  }
  if (server.arg("action") == "clear_device_pin") {
    if (!deckAuth::clearDevicePin()) {
      sendJsonMessage(500, false, "Could not remove device PIN.");
      return;
    }
    sendJsonMessage(200, true, "Device PIN removed.");
    return;
  }
  if (server.arg("action") == "disable") {
    if (!deckAuth::disable()) {
      sendJsonMessage(500, false, "Could not disable authentication.");
      return;
    }
    sendJsonMessage(200, true, "Authentication disabled.");
    return;
  }
  if (server.arg("action") != "set") {
    sendJsonMessage(400, false, "Unknown authentication action.");
    return;
  }
  const String password = server.arg("password");
  if (password.length() < 8 || password.length() > 64) {
    sendJsonMessage(400, false, "Password must be 8 to 64 characters.");
    return;
  }
  if (!deckAuth::setPassword(password)) {
    sendJsonMessage(500, false, "Could not save the password.");
    return;
  }
  sendJsonMessage(200, true, "Authentication enabled. Browser login required.");
}

static void handleDebugStatus() {
  JsonDocument doc;
  doc["enabled"] = debugLogRequested();
  doc["available"] = debugLogActive();
  String response;
  serializeJson(doc, response);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", response);
}

static void handleDebugSave() {
  const String enabled = server.arg("enabled");
  if (enabled != "0" && enabled != "1") {
    sendJsonMessage(400, false, "Expected enabled=0 or enabled=1.");
    return;
  }
  if (restartAt || otaInProgress) {
    sendJsonMessage(409, false, "A firmware upload or restart is in progress.");
    return;
  }
  const bool requested = enabled == "1";
  if (requested == debugLogRequested()) {
    sendJsonMessage(200, true, "Debug mode is already set.");
    return;
  }
  if (!debugLogSave(requested)) {
    sendJsonMessage(500, false, "Could not save debug mode.");
    return;
  }
  sendJsonMessage(200, true, "Debug mode saved. Restarting...", true);
  scheduleRestart(1000);
}

static void handleDebugLogs() {
  server.sendHeader("Cache-Control", "no-store");
  if (!debugLogActive()) {
    server.send(404, "text/plain", "Debug logs unavailable");
    return;
  }
  uint32_t cursor = strtoul(server.arg("after").c_str(), nullptr, 10);
  char chunk[2048];
  const size_t count = debugLogRead(cursor, chunk, sizeof(chunk) - 1);
  chunk[count] = '\0';
  server.sendHeader("X-Log-Cursor", String(cursor));
  server.send(200, "text/plain; charset=utf-8", chunk);
}

void initWebServer() {
  deckAuth::begin();
  server.on("/generate_204", HTTP_GET, [] {
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Handler, "/generate_204", "GET");
    handleCaptiveDetect();
  });
  server.on("/gen_204", HTTP_GET, [] {
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Handler, "/gen_204", "GET");
    handleCaptiveDetect();
  });
  server.on("/connecttest.txt", HTTP_GET, [] {
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Handler, "/connecttest.txt", "GET");
    handleCaptiveDetect();
  });
  server.on("/hotspot-detect.html", HTTP_GET, [] {
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Handler, "/hotspot-detect.html", "GET");
    handleCaptiveDetect();
  });
  server.on("/canonical.html", HTTP_GET, [] {
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Handler, "/canonical.html", "GET");
    handleCaptiveDetect();
  });

  authOn("/api/debug", HTTP_GET, handleDebugStatus);
  authOn("/api/debug", HTTP_POST, handleDebugSave);
  authOn("/api/debug/logs", HTTP_GET, handleDebugLogs);
  authOn("/api/auth", HTTP_GET, handleAuthStatus);
  authOn("/api/auth", HTTP_POST, handleAuthSave);
  authOn("/", HTTP_GET, handleRoot);
  authOn("/portal.css", HTTP_GET, handlePortalCss);
  authOn("/portal-layout.css", HTTP_GET, handlePortalLayoutCss);
  authOn("/portal.js", HTTP_GET, handlePortalJs);
  authOn("/save/wifi", HTTP_POST, handleSaveWifiLegacy);
  authOn("/save/display", HTTP_POST, handleSaveDisplay);
  authOn("/save/sd", HTTP_POST, handleSaveSd);
  authOn("/api/sd/format", HTTP_POST, handleSdFormat);
  authOn("/save/wallpapers", HTTP_POST, handleSaveWallpapers);
  authOn("/save/light", HTTP_POST, handleSaveLight);
  authOn("/save/hardware", HTTP_POST, handleSaveHardware);
  authOn("/save/sounds", HTTP_POST, handleSaveSounds);
  authOn("/save/voice", HTTP_POST, handleSaveVoice);
  authOn("/save/advanced", HTTP_POST, handleSaveAdvanced);
  authOn("/led/preview", HTTP_POST, handleLedPreview);
  authOn("/haptic/test", HTTP_POST, handleHapticTest);
  authOn("/api/agent/chimes", HTTP_GET, [](){
    if (!agentModulePresent()) { sendJsonMessage(409,false,"Start Voice Assist first"); return; }
    JsonDocument doc; agentChimeSettingsJson(doc.to<JsonObject>());
    String out; serializeJson(doc,out); server.send(200,"application/json",out);
  });
  authOn("/api/agent/chimes", HTTP_POST, [](){
    if (!agentModulePresent()) { sendJsonMessage(409,false,"Start Voice Assist first"); return; }
    String err;
    if (!agentSaveChimes(server.arg("wake"),server.arg("end"),err)) {
      sendJsonMessage(400,false,err.c_str()); return;
    }
    JsonDocument doc;
    agentChimeSettingsJson(doc.to<JsonObject>());
    String out; serializeJson(doc,out); server.send(200,"application/json",out);
  });
  authOn("/api/agent/wake", HTTP_POST, [](){
    if(!agentModulePresent()){sendJsonMessage(409,false,"Start Voice Assist first");return;}
    const bool on=server.arg("enabled")=="1";
    int cutoff=server.arg("cutoff").toInt(),window=server.arg("window").toInt(),step=server.arg("step").toInt(),arena=server.arg("arena").toInt();
    if(on&&(cutoff<1||cutoff>100||window<1||window>20||step<5||step>30||arena<16000||arena>131072)){
      sendJsonMessage(400,false,"Invalid wake model settings");return;
    }
    String err;
    if(!agentWakeConfigure(on,cutoff,window,step,arena,err)){sendJsonMessage(409,false,err.c_str());return;}
    sendJsonMessage(202,true,on?"Starting local wake word":"Stopping wake word");
  });
  authOn("/api/agent/model", HTTP_POST, [](){
    // Multipart chunks are assembled only in bounded PSRAM, then verified before storage.
    finishWakeUpload();
  }, [](){
    receiveWakeUpload();
  });
  authOn("/api/agent", HTTP_GET, [](){
    JsonDocument doc; agentStatusJson(doc.to<JsonObject>()); String out; serializeJson(doc,out); server.send(200,"application/json",out);
  });
  authOn("/api/agent", HTTP_POST, [](){
    if (!agentModulePresent()) { sendJsonMessage(409,false,"Start Voice Assist first"); return; }
    const String op=server.arg("action");
    if((op=="start"||op=="test")&&agentVoiceControlsSupported()&&!agentVoiceControlState(VOICE_MICROPHONE)){
      sendJsonMessage(409,false,"Enable the microphone first");return;
    }
    if(op=="start")agentStart();
    else if(op=="stop")agentStop();
    else if(op=="test"){uint8_t pga,boost,source;agentMicSettings(pga,boost,source);agentMicTest(pga,boost);}
    else if(op=="mic-input"){
      auto readInt=[&](const char* name,int max)->int{String v=server.arg(name);if(!v.length()||v.length()>2)return -1;for(size_t i=0;i<v.length();++i)if(v[i]<'0'||v[i]>'9')return -1;int n=v.toInt();return n<=max?n:-1;};
      const int pga=readInt("pga",14),boost=readInt("boost_db",24),source=readInt("source",2);
      if(pga<0||boost<0||source<0){sendJsonMessage(400,false,"Invalid microphone settings");return;}
      String error;if(!agentSetMicSettings(pga,boost,source,error)){sendJsonMessage(409,false,error.c_str());return;}
      sendJsonMessage(200,true,"Microphone settings saved.");return;
    }
    else {sendJsonMessage(400,false,"Unknown voice action");return;}
    sendJsonMessage(202,true,"Voice action requested.");
  });
  authOn("/api/audio", HTTP_GET, handleAudioGet);
  server.on("/api/audio/play.wav", HTTP_GET, handleAudioStream);
  server.on("/api/audio/play.wav", HTTP_HEAD, handleAudioStream);
  authOn("/api/audio/test", HTTP_POST, handleAudioTest);
  authOn("/api/audio/stop", HTTP_POST, handleAudioStop);
  authOn("/api/audio/upload", HTTP_POST, handleAudioUploadFinish, handleAudioUpload);
  authOn("/api/audio/delete", HTTP_POST, handleAudioDelete);
  authOn("/save/notifications", HTTP_POST, handleSaveNotifications);
  authOn("/api/deck/notify", HTTP_POST, handleNotify);
  authOn("/save/clock", HTTP_POST, handleSaveClock);
  authOn("/api/clock/detect", HTTP_POST, handleAutoTimezone);
  authOn("/save/network", HTTP_POST, handleSaveNetwork);
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
  authOn("/api/office/bambu", HTTP_GET, handleOfficePrinterStatus);
  authOn("/api/office/bambu", HTTP_POST, handleOfficePrinterSave);
  authOn("/api/office/bambu/light", HTTP_POST, handleOfficePrinterLight);
  authOn("/api/office/bambu/discover", HTTP_GET, handleOfficePrinterDiscover);
#endif
  authOn("/api/firmware/updates", HTTP_GET, handleUpdateStatus);
  authOn("/api/firmware/updates/check", HTTP_POST, handleUpdateCheck);
  authOn("/api/firmware/updates/download", HTTP_POST, handleUpdateDownload);
  authOn("/api/firmware/updates/confirm-on-device", HTTP_POST, handleUpdateConfirmOnDevice);
  authOn("/api/firmware/updates/preferences", HTTP_POST, handleUpdatePreferences);
  authOn("/api/config", HTTP_GET, handleApiConfig);
  authOn("/api/config/export", HTTP_GET, handleConfigExport);
  authOn("/api/config/import", HTTP_POST, handleConfigImport);
  authOn("/api/nvs", HTTP_GET, handleNvsStatus);
  authOn("/api/nvs/keys", HTTP_GET, handleNvsKeys);
  authOn("/api/nvs/cleanup", HTTP_POST, handleNvsCleanup);
  authOn("/api/nvs/migrate", HTTP_POST, handleNvsPortableMigration);
  authOn("/api/factory-reset", HTTP_POST, handleFactoryReset);
  authOn("/api/status", HTTP_GET, handleApiStatus);
  authOn("/screen_live.bmp", HTTP_GET, handleLiveScreenshot);
  authOn("/screen_live.jpg", HTTP_GET, handleLiveJpeg);
  authOn("/api/deck/swipe", HTTP_POST, handleDeckSwipe);
  authOn("/api/deck/panel", HTTP_POST, handleDeckPanel);
  authOn("/api/deck/card", HTTP_POST, handleDeckCard);
  authOn("/api/deck/tap", HTTP_POST, handleDeckTap);
  authOn("/api/deck/http-test", HTTP_POST, handleHttpTestPost);
  authOn("/api/deck/http-test", HTTP_GET, handleHttpTestGet);
  authOn("/api/deck/confirm", HTTP_POST, handleDeckConfirm);
  authOn("/api/deck/slide", HTTP_POST, handleDeckSlide);
  authOn("/api/deck/edit", HTTP_POST, handleDeckEdit);
  authOn("/api/deck/screen", HTTP_POST, handleDeckScreen);
  authOn("/deck", HTTP_GET, handleDeckPage);
  authOn("/tactula-mark.svg", HTTP_GET, handleTactulaMark);
  authOn("/deck.js", HTTP_GET, handleDeckJs);
  authOn("/api/deck/icons", HTTP_GET, handleIconsStatus);
  authOn("/api/deck/icons/remove", HTTP_POST, handleIconsRemove);
  authOn("/api/deck/brand", HTTP_GET, handleBrandStatus);
  authOn("/api/deck/brand", HTTP_POST, handleBrandFinish, handleBrandUpload);
  authOn("/api/deck/brand/remove", HTTP_POST, handleBrandRemove);
  authOn("/api/bedroom/icons", HTTP_GET, handleBedroomIconList);
  authOn("/api/bedroom/icons/file", HTTP_GET, handleBedroomIconFile);
  authOn("/api/bedroom/icons/upload", HTTP_POST, handleBedroomIconFinish, handleBedroomIconUpload);
  authOn("/api/bedroom/icons/delete", HTTP_POST, handleBedroomIconDelete);
  authOn("/cbi.otf", HTTP_GET, []() { handleBrandFile(true); });
  authOn("/cbi.names", HTTP_GET, []() { handleBrandFile(false); });
  authOn("/api/deck/wallpaper", HTTP_GET, handleWallStatus);
  authOn("/api/deck/walls", HTTP_GET, handleWallsStatus);
  authOn("/api/deck/walls/file", HTTP_GET, handleWallsFile);
  authOn("/api/deck/walls", HTTP_POST, handleWallFinish, handleWallUpload);
  authOn("/api/deck/walls/delete", HTTP_POST, handleWallsDelete);
  authOn("/api/deck/walls/show", HTTP_POST, handleWallsShow);
  authOn("/api/deck/walls/next", HTTP_POST, handleWallsNext);
  authOn("/api/deck/daily", HTTP_GET, handleDailyStatus);
  authOn("/api/deck/daily/run", HTTP_POST, handleDailyRun);
  authOn("/api/deck/wallpaper/remove", HTTP_POST, handleWallRemove);
  authOn("/api/deck/bench", HTTP_POST, handleDeckBench);
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  authOn("/api/extensions",HTTP_GET,[](){
    String json=deck::extensionStatus();
    if(!json.length()){sendJsonMessage(503,false,"Extension inventory temporarily unavailable");return;}
    server.send(200,"application/json",json);
  });
  authOn("/api/extensions/action",HTTP_POST,[](){
    if(!deckAuth::enabled()){sendJsonMessage(403,false,"Enable portal authentication first");return;}
    String err;bool ok=deck::extensionRequest(server.arg("action"),server.arg("id"),err);
    sendJsonMessage(ok?200:400,ok,ok?"Extension operation accepted":err.c_str());
  });
  authOn("/api/modules/native/options",HTTP_GET,[](){
    String json,error;if(!deck::nativeSelectionOptions(server.arg("id"),json,error)){sendJsonMessage(503,false,error.c_str());return;}
    server.send(200,"application/json",json);
  });
  authOn("/api/modules/native",HTTP_GET,[](){
    String json=deck::nativeStatus();
    if(!json.length()){sendJsonMessage(503,false,"Native module inventory temporarily unavailable");return;}
    server.send(200,"application/json",json);
  });
  authOn("/api/modules/native/attributes",HTTP_GET,[](){
    String json;if(!deck::nativeAttributeDiagnostics(server.arg("id"),json)){sendJsonMessage(503,false,"Attribute diagnostics unavailable");return;}
    server.send(200,"application/json",json);
  });
  authOn("/api/modules/native/start",HTTP_POST,[](){
    if (!deckAuth::enabled()) { sendJsonMessage(403,false,"Enable portal authentication first"); return; }
    String err; bool ok=deck::nativeStart(err,server.arg("prefix"),server.arg("id"));
    sendJsonMessage(ok?200:400,ok,ok?"Native module started":err.c_str());
  });
  authOn("/api/modules/native/stop",HTTP_POST,[](){
    String err; bool ok=deck::nativeStop(server.arg("id"),err);
    sendJsonMessage(ok?200:400,ok,ok?"Native module stopped":err.c_str());
  });
  authOn("/api/modules/native/config",HTTP_POST,[](){
    if (!deckAuth::enabled()) { sendJsonMessage(403,false,"Enable portal authentication first"); return; }
    if(server.arg("autostart")!="0" && server.arg("autostart")!="1") {sendJsonMessage(400,false,"Invalid autostart setting");return;}
    String err;bool ok=deck::nativeConfigure(server.arg("id"),server.arg("autostart")=="1",server.arg("config"),err);
    sendJsonMessage(ok?200:400,ok,ok?"Module settings saved":err.c_str());
  });
  authOn("/api/modules/native/asset",HTTP_GET,[](){
    if(!deckAuth::enabled()){sendJsonMessage(403,false,"Enable portal authentication first");return;}
    String name=server.arg("name"),out;
    if(!deck::nativeWebAsset(server.arg("id"),name,out)){sendJsonMessage(404,false,"Module asset unavailable");return;}
    server.sendHeader("Cache-Control","no-store");
    server.sendHeader("X-Content-Type-Options","nosniff");
    server.send(200,name=="page.js"?"text/javascript":name=="page.css"?"text/css":"text/plain",out);
  });
  authOn("/api/modules/native/page",HTTP_GET,[](){
    String json,err;if(!deck::nativeWebPage(server.arg("id"),server.arg("scope"),json,err)){sendJsonMessage(400,false,err.c_str());return;}server.send(200,"application/json",json);
  });
  authOn("/api/modules/native/action",HTTP_POST,[](){
    if(!deckAuth::enabled()){sendJsonMessage(403,false,"Enable portal authentication first");return;}
    String err;bool ok=deck::nativeWebAction(server.arg("id"),server.arg("scope"),server.arg("action"),err);
    sendJsonMessage(ok?200:400,ok,ok?"Action requested":err.c_str());
  });
  authOn("/api/modules/native/fields",HTTP_POST,[](){
    if(!deckAuth::enabled()){sendJsonMessage(403,false,"Enable portal authentication first");return;}
    String err;bool ok=deck::nativeFieldSave(server.arg("id"),server.arg("scope"),server.arg("values"),err);
    sendJsonMessage(ok?200:400,ok,ok?"Module configuration saved":err.c_str());
  });
  authOn("/api/modules/native/recover",HTTP_POST,[](){
    if (!deckAuth::enabled()) { sendJsonMessage(403,false,"Enable portal authentication first"); return; }
    String err;bool ok=deck::nativeResumeAutostart(err);
    sendJsonMessage(ok?200:400,ok,ok?"Recovery cleared; reboot to autostart":err.c_str());
  });
  authOn("/api/modules/native/remove",HTTP_POST,[](){
    if (!deckAuth::enabled()) { sendJsonMessage(403,false,"Enable portal authentication first"); return; }
    if(deck::extensionManaged(server.arg("id"))){sendJsonMessage(400,false,"Use Extensions Manager to uninstall signed releases");return;}
    String err; bool ok=deck::nativeRemove(server.arg("id"),err);
    sendJsonMessage(ok?200:400,ok,ok?"Native module removed":err.c_str());
  });
  authOn("/api/modules/native/upload",HTTP_POST,[](){
    if (!deckAuth::enabled()) { sendJsonMessage(403,false,"Enable portal authentication first"); return; }
    static_cast<void>(0);
    // Upload state is held by the helpers above the route registration.
    nativeUploadFinish();
  },nativeUploadChunk);
#endif
  authOn("/api/modules/widgets", HTTP_GET, []() {
    server.send(200, "application/json", deck::modulesWidgetRegistry());
  });
#endif
#if defined(BOARD_IS_JC8012P4A1C)
  authOn("/api/deck/scanout-hold", HTTP_POST, handleDeckScanoutHold);
  authOn("/api/deck/dma-live", HTTP_POST, handleDeckDmaLiveReload);
  authOn("/api/deck/dma-live", HTTP_GET, []() {
    sendJsonMessage(200, true, p4Board::liveReloadActive() ?
                    "Live DMA reload active" : "Live DMA reload endpoint ready; normal or static mode");
  });
  authOn("/api/deck/dma-stop", HTTP_POST, []() {
    if (p4Board::liveReloadActive() && !p4Board::setDmaBootEnabled(false)) {
      sendJsonMessage(500, false, "Could not save legacy boot mode");
      return;
    }
    deckStopDisplayTest();
    sendJsonMessage(200, true, "Display test stop requested; live reload disabled for future boots");
  });
  authOn("/api/deck/dma-enable-boot", HTTP_POST, []() {
    bool enable = true;
#if defined(BOARD_IS_WAVESHARE_7B)
    const String requested = server.arg("enabled");
    if(requested.length() && requested!="0" && requested!="1"){
      sendJsonMessage(400,false,"Invalid display driver mode");
      return;
    }
    enable = requested!="0";
    if(enable && p4Board::liveReloadActive()){
      sendJsonMessage(409,false,"Live DMA is already active.");
      return;
    }
#endif
    const bool restart = server.arg("restart") == "1";
    const auto update = firmwareUpdate::snapshot();
    esp_ota_img_states_t state;
    if (otaInProgress || restartAt || update.downloading || update.staged || update.remoteInstalling ||
        (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
         (state == ESP_OTA_IMG_NEW || state == ESP_OTA_IMG_PENDING_VERIFY))
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
        || deck::extensionBusy() || deck::extensionTransitioning()
#endif
        ) {
      sendJsonMessage(409, false, "Finish firmware or extension updates before restoring live DMA.");
      return;
    }
    if (!p4Board::setDmaBootEnabled(enable)) {
      sendJsonMessage(500, false, "Could not save DMA boot mode");
      return;
    }
    sendJsonMessage(200, true, enable ?
                    (restart ? "Live DMA enabled. Restarting..." : "Automatic live DMA enabled for next boot; reboot normally") :
                    (restart ? "Original display driver selected. Restarting..." : "Original display driver selected for next boot"), restart);
    if (restart) scheduleRestart(1500);
  });
#if !defined(BOARD_IS_WAVESHARE_7B) && defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  authOn("/api/deck/extension-trace", HTTP_GET, [](){
    JsonDocument doc;
    doc["software"] = deck::extensionSoftwareSha();
    doc["last_crash"] = lastCrash();
    doc["trace"] = lastExtensionCrashTrace();
    String output;serializeJson(doc,output);
    server.sendHeader("Cache-Control","no-store");
    server.send(200,"application/json",output);
  });
  authOn("/api/deck/extension-trace", HTTP_POST, [](){
    const String mode=server.arg("mode");
    if(server.header("X-Tactula-Cleanup")!="1"||(mode!="software"&&mode!="hardware")){
      sendJsonMessage(400,false,"Invalid SHA diagnostic request");return;
    }
    if(otaInProgress||restartAt||deck::extensionBusy()||deck::extensionTransitioning()){
      sendJsonMessage(409,false,"Wait for extension or firmware work to finish");return;
    }
    deck::extensionSetSoftwareSha(mode=="software");
    extensionCrashTrace("SHA mode selected",mode.c_str());
    sendJsonMessage(200,true,"Extension SHA mode changed for this boot only");
  });
#endif
  authOn("/api/deck/dma-reload", HTTP_POST, handleDeckDmaReload);
  authOn("/api/deck/dma-reload", HTTP_GET, []() {
    sendJsonMessage(200, true, "DMA auto-reload diagnostic endpoint v1");
  });
  authOn("/api/p4/diagnostics", HTTP_GET, handleP4DiagnosticsStatus);
  authOn("/api/p4/diagnostics", HTTP_POST, handleP4DiagnosticsSave);
#endif
  authOn("/api/deck/frame", HTTP_GET, handleFrameGet);
  authOn("/api/deck/frame", HTTP_POST, handleFramePost);
  authOn("/api/deck/prefs", HTTP_POST, handleDeckPrefs);
  authOn("/api/deck/icons", HTTP_POST, handleIconsFinish, handleIconsUpload);
  authOn("/mdi.ttf", HTTP_GET, handleIconsFont);
  authOn("/api/storage", HTTP_GET, handleFlashStorageStatus);
  authOn("/api/storage/initialize", HTTP_POST, handleFlashStorageInitialize);
  authOn("/api/deck", HTTP_GET, handleDeckGet);
  authOn("/api/deck", HTTP_POST, handleDeckPost);
  authOn("/api/onboarding", HTTP_GET, handleOnboardingStatus);
  authOn("/api/onboarding/dismiss", HTTP_POST, handleOnboardingDismiss);
  authOn("/api/onboarding/starter", HTTP_POST, handleOnboardingStarter);
  authOn("/api/ha/status", HTTP_GET, handleHaStatus);
  authOn("/api/ha/config", HTTP_POST, handleHaConfig);
  authOn("/api/ha/forget", HTTP_POST, handleHaForget);
  authOn("/api/ha/entities", HTTP_GET, handleHaEntities);
  authOn("/api/companion/sounds", HTTP_GET, handleCompanionSounds);
  authOn("/api/companion/sounds/refresh", HTTP_POST, handleCompanionSoundRefresh);
  authOn("/ota/upload", HTTP_POST, handleOtaFinish, handleOtaUpload);

  const char* headers[] = { "X-MD5", "Content-Type", "Authorization", "Range", "X-Tactula-Cleanup" };
  server.collectHeaders(headers, 5);

  server.onNotFound([] {
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Handler, "(unmatched)", traceHttpMethod(server.method()));
    handleNotFound();
  });
  server.begin();
  debugSerial.println("Web server started on :80");
}

void handleWebServer() {
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT && defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  deck::extensionPoll();
#endif
  static uint32_t lastSoundPoll = 0;
  if (millis()-lastSoundPoll >= 1000) { lastSoundPoll = millis(); soundCataloguePoll(); }
  {
#if defined(BOARD_IS_WAVESHARE_7B)
    static uint32_t lastHttpPoll = 0;
    const uint32_t now = millis();
    // Keep extension/cleanup/restart handling on every loop. Limit only
    // HTTP dispatch frequency; OTA upload handling stays unthrottled.
    if (otaInProgress || uint32_t(now - lastHttpPoll) >= 5U) {
      lastHttpPoll = now;
#endif
    p4Trace::HttpScope trace(p4Trace::HttpPhase::Client);
    const uint32_t started = millis();
    server.handleClient();
    const uint32_t elapsed = millis() - started;
    if (debugLogActive() && elapsed >= 250)
      debugSerial.printf("Web: handleClient took %lu ms\n", (unsigned long)elapsed);
#if defined(BOARD_IS_WAVESHARE_7B)
    }
#endif
  }
  p4Trace::HttpScope cleanup(p4Trace::HttpPhase::Cleanup);
  // Parsing can fail after a file ends without calling the finish handler.
  if (wallParts) {
    wallUploadCleanup();
    wallParts = 0;
    wallComplete = false;
    wallError = "";
  }
  if (brandParts) brandUploadCleanup();
  // A failed update shows its error for a moment, then the previous screen.
  if (otaFailedAt && millis() - otaFailedAt > 4000) {
    otaFailedAt = 0;
    if (getScreenState() == SCREEN_OTA_UPDATE) setScreenState(otaPrevScreen);
  }
  if (restartAt != 0 && millis() >= restartAt) {
    debugSerial.println("Rebooting...");
    Serial.flush();
    if (eraseWifiAtRestart) {
      WiFi.disconnect(true, true);
      delay(50);
    }
    ESP.restart();
  }
}

// Prevent simultaneous automatic and manually uploaded OTA writes.
bool webOtaBusy() { return otaInProgress || restartAt != 0; }
