// MQTT UI bridge. The loop task owns every call here.
#include "deck_ui_int.h"
#include "deck_mqtt.h"
#include "psram_json.h"
#include "debug_log.h"

namespace {
std::vector<String> pageNames() {
  std::vector<String> names;
  for (int i = 0; i < deckui::s_count; i++) {
    const auto* def = deckui::s_pages[i].def;
    const String base = def->name.length() ? def->name : def->id;
    String name = base;
    int suffix = 2;
    while (std::find(names.begin(), names.end(), name) != names.end()) name = base + " (" + suffix++ + ")";
    names.push_back(name);
  }
  return names;
}

// The fonts cover ASCII, U+00A0..U+017F (Polish included) and the bullet; typographic
// punctuation is mapped like track names, anything else becomes '?'.
String messageText(const String& payload) {
  String out;
  const size_t n = min(payload.length(), (size_t)200);
  for (size_t i = 0; i < n;) {
    const uint8_t c = payload[i];
    if (i + 2 < n && c == 0xE2 && (uint8_t)payload[i + 1] == 0x80) {
      const uint8_t p = payload[i + 2];
      const char* rep = p == 0x98 || p == 0x99 ? "'" : p == 0x9C || p == 0x9D ? "\"" :
                        p == 0x93 || p == 0x94 ? "-" : p == 0xA6 ? "..." : p == 0xA2 ? "\xE2\x80\xA2" : nullptr;
      if (rep) { out += rep; i += 3; continue; }
    }
    if (i + 1 < n && c >= 0xC2 && c <= 0xC5 && ((uint8_t)payload[i + 1] & 0xC0) == 0x80) {
      out += (char)c;
      out += (char)payload[i + 1];
      i += 2;
    } else if (c < 128) {
      out += c >= 32 && c < 127 ? (char)c : ' ';
      i++;
    } else {
      out += '?';
      i++;
      while (i < n && ((uint8_t)payload[i] & 0xC0) == 0x80) i++;
    }
  }
  return out;
}
}  // namespace

bool deckReceiveNotification(const String& payload, String& error) {
  using namespace deckui;
  if (!presenceSettings.notifyEnabled) { error = "Notifications disabled"; return false; }
  if (payload.length() > 600) { error = "Payload exceeds 600 bytes"; return false; }
  String raw = payload; raw.trim();
  if (!raw.length()) { error = "Empty notification"; return false; }
  NotificationOptions opts;
  opts.style = presenceSettings.notifyStyle;
  opts.seconds = presenceSettings.notifySeconds;
  opts.wake = presenceSettings.notifyWake;
  String id, title = "Notification", message, severity = "info";
  bool persistent = presenceSettings.notifyPersistent;
  if (raw[0] == '{') {
    JsonDocument doc(psramJson());
    if (deserializeJson(doc, raw) || !doc.is<JsonObject>()) { error = "Invalid JSON"; return false; }
    for (const char* key : {"id", "title", "message", "severity", "action", "style", "look", "icon", "color", "sound", "player", "sound_output"}) {
      if (!doc[key].isNull() && !doc[key].is<const char*>()) { error = String("Invalid ") + key; return false; }
    }
    id = doc["id"] | "";
    if (id.length() > 48) { error = "ID exceeds 48 bytes"; return false; }
    const String action = doc["action"] | "";
    if (action == "dismiss" && id.length()) { notificationDismiss(id); return true; }
    if (action.length() && action != "show") { error = "Invalid action"; return false; }
    if (!doc["message"].is<const char*>()) { error = "Message required"; return false; }
    for (const char* key : {"persistent", "silent", "wake", "repeat_chime"}) {
      if (!doc[key].isNull() && !doc[key].is<bool>()) { error = String("Invalid ") + key; return false; }
    }
    title = messageText(String(doc["title"] | "Notification").substring(0, 64));
    message = messageText(doc["message"].as<String>());
    severity = doc["severity"] | "info";
    if (severity != "success" && severity != "warning" && severity != "error") severity = "info";
    persistent = doc["persistent"] | persistent;
    opts.silent = doc["silent"] | false;
    opts.wake = doc["wake"] | opts.wake;
    const String style = doc["style"] | (doc["look"] | "");
    if (style.length()) {
      if (style == "sheet") opts.style = 0;
      else if (style == "banner") opts.style = 1;
      else if (style == "fullscreen" || style == "full") opts.style = 2;
      else if (style == "toast") opts.style = 3;
      else { error = "Invalid style"; return false; }
    }
    if (!doc["timeout"].isNull()) {
      if (!doc["timeout"].is<int>() || doc["timeout"].as<int>() < 0 || doc["timeout"].as<int>() > 120 ||
          (doc["timeout"].as<int>() > 0 && doc["timeout"].as<int>() < 3)) {
        error = "Timeout must be 0 or 3..120 seconds"; return false;
      }
      const int timeout = doc["timeout"].as<int>();
      if (!timeout) persistent = true;
      else { opts.seconds = timeout; if (doc["persistent"].isNull()) persistent = false; }
    }
    if (!doc["tts"].isNull()) {
      if (doc["tts"].is<bool>()) opts.speechOverride = doc["tts"].as<bool>() ? 1 : 0;
      else if (doc["tts"].is<const char*>()) {
        opts.speech = messageText(doc["tts"].as<String>());
        opts.speech.trim();
        if (!opts.speech.length()) { error = "Empty TTS message"; return false; }
        opts.speechOverride = 1;
      } else { error = "TTS must be a boolean or text"; return false; }
    }
    if (!doc["chime"].isNull()) {
      if (!doc["chime"].is<bool>()) { error = "Invalid chime"; return false; }
      opts.chimeOverride = doc["chime"].as<bool>() ? 1 : 0;
    }
    const String output = doc["sound_output"] | "";
    if(output.length()){
      if(output=="local")opts.soundOutput=1;
      else if(output=="remote")opts.soundOutput=2;
      else if(output=="both")opts.soundOutput=3;
      else if(output=="silent")opts.soundOutput=0;
      else {error="Invalid sound output";return false;}
      // An explicit sound routing is chime-only; silent/night still win.
      opts.speechOverride=0;
      if(opts.chimeOverride<0)opts.chimeOverride=opts.soundOutput?1:0;
    }
    opts.repeatChime = doc["repeat_chime"] | false;
    if (opts.repeatChime) {
      if (!persistent) { error = "Repeating chime requires a persistent notification"; return false; }
      opts.speechOverride = 0;
    }
    if (!doc["repeat_duration_ms"].isNull()) {
      if (!doc["repeat_duration_ms"].is<uint32_t>() || doc["repeat_duration_ms"].as<uint32_t>() > 600000) {
        error = "Invalid repeat sound duration"; return false;
      }
      opts.repeatSoundMs = doc["repeat_duration_ms"].as<uint32_t>();
    }
    opts.sound = doc["sound"] | "";
    opts.player = doc["player"] | "";
    const bool remoteSound = opts.sound.startsWith("media-source://") || opts.sound.startsWith("http://") || opts.sound.startsWith("https://");
    if (opts.sound.length() > 512 || (opts.sound.length() && !remoteSound && !audioRemoteName(opts.sound))) {
      error = "Invalid sound"; return false;
    }
    for (size_t k=0; k<opts.sound.length(); ++k)
      if ((uint8_t)opts.sound[k] < 32 || opts.sound[k] == 127) { error = "Invalid sound"; return false; }
    if (opts.player.length()) {
      if (!opts.player.startsWith("media_player.") || opts.player.length() <= 13 || opts.player.length() > 80) { error = "Invalid player"; return false; }
      for (size_t k=13; k<opts.player.length(); ++k) {
        const char ch=opts.player[k];
        if (!(ch=='_' || (ch>='a' && ch<='z') || (ch>='0' && ch<='9'))) { error = "Invalid player"; return false; }
      }
    }
    opts.icon = doc["icon"] | "";
    if (opts.icon.length() > 64) { error = "Icon exceeds 64 bytes"; return false; }
    const String colour = doc["color"] | "";
    if (colour.length()) {
      if (colour.length() != 7 || colour[0] != '#') { error = "Color must be #RRGGBB"; return false; }
      uint32_t rgb = 0;
      for (int i = 1; i < 7; ++i) {
        const char c = colour[i];
        const int digit = c >= '0' && c <= '9' ? c-'0' : c >= 'a' && c <= 'f' ? c-'a'+10 : c >= 'A' && c <= 'F' ? c-'A'+10 : -1;
        if (digit < 0) { error = "Color must be #RRGGBB"; return false; }
        rgb = (rgb << 4) | digit;
      }
      opts.color = rgb;
    }
  } else message = messageText(raw);
  message.trim();
  if (!message.length()) { error = "Empty message"; return false; }
  // A persistent toast would have no obvious lifetime; use a dismissible banner.
  if (persistent && opts.style == 3) opts.style = 1;
  if (!notificationReceive(id, title, message, severity, persistent, opts)) {
    error = "Notification queue full"; return false;
  }
  return true;
}

bool mqttUiReady() { return deckui::s_disp && !deck::compOwnsScreen(); }

void mqttUiSnapshot(MqttSnapshot& out) {
  using namespace deckui;
  const bool lit = !manualDisplayOff() && currentBacklightLevel() != 0;
  out.state[MQ_SCREEN] = String("{\"state\":\"") + (lit ? "ON" : "OFF") + "\",\"brightness\":" + screenLevelRef() + "}";
  out.pages = pageNames();
  const int active = sh.active;
  if (active >= 0 && active < (int)out.pages.size()) out.state[MQ_PAGE] = out.pages[active];
  out.state[MQ_NIGHT] = nightBrightnessActive() ? "ON" : "OFF";
  // Match the 0-100% web slider while storing full 8-bit PWM in NVS.
  out.state[MQ_SCREEN_BRIGHTNESS] = String((brightness * 100U + 127U) / 255U);
  out.state[MQ_NIGHT_BRIGHTNESS] = String((backlightSettings.nightBrightness * 100U + 127U) / 255U);
  const uint32_t touch = touchLastActivity();
  out.state[MQ_TOUCH] = touch && millis() - touch < 60000 ? "ON" : "OFF";
  out.led = ledSettings.enabled && ledPinValid();
  out.state[MQ_LED] = String("{\"state\":\"") + (ledHaLevel() == 0 ? "OFF" : "ON") + "\",\"brightness\":" + ledDayLevel() + "}";
}

void mqttUiCommand(MqttObject object, const String& payload) {
  using namespace deckui;
  if (object == MQ_PAGE) {
    if (s_ed.root) return;  // never drop an unsaved on-device edit
    const auto names = pageNames();
    for (size_t i = 0; i < names.size(); i++) {
      if (names[i] != payload) continue;
      deckPresenceWake();
      hidePanelNow();
      closeModal();
      goToPage(s_pages[i].def->id);
      return;
    }
  } else if (object == MQ_NIGHT) {
    if (payload != "ON" && payload != "OFF") return;
    setManualNight(payload == "ON");
    updateBacklightControl();
    qpSyncValues();
  } else if (object == MQ_NIGHT_BRIGHTNESS || object == MQ_SCREEN_BRIGHTNESS) {
    // MQTT number command: accept only a whole percentage from 0 to 100.
    // Reject partial strings such as "13foo" instead of silently applying 13.
    if (payload.isEmpty() || payload.length() > 3) return;
    unsigned int percent = 0;
    for (size_t i = 0; i < payload.length(); ++i) {
      const char c = payload[i];
      if (c < '0' || c > '9') return;
      percent = percent * 10 + (c - '0');
    }
    if (percent > 100 || (object == MQ_SCREEN_BRIGHTNESS && percent == 0)) return;
    const uint8_t level = (uint8_t)((percent * 255U + 50U) / 100U);
    uint8_t& storedLevel = object == MQ_SCREEN_BRIGHTNESS ? brightness : backlightSettings.nightBrightness;
    if (storedLevel == level) return;
    storedLevel = level;
    refreshBacklightControl();
    updateBacklightControl();
    qpSyncValues();
    saveSettings();
  } else if (object == MQ_MESSAGE) {
    String error;
    if (!deckReceiveNotification(payload, error))
      debugSerial.printf("Notification: %s\n", error.c_str());
  } else if (object == MQ_SCREEN || object == MQ_LED) {
    JsonDocument doc(psramJson());
    if (deserializeJson(doc, payload) || !doc.is<JsonObject>()) return;
    const String state = doc["state"] | "";
    if (state.length() && state != "ON" && state != "OFF") return;
    const bool hasLevel = !doc["brightness"].isNull();
    const int level = doc["brightness"] | 0;
    if (hasLevel && (!doc["brightness"].is<int>() || level < (object == MQ_SCREEN ? 1 : 0) || level > 255)) return;
    if (object == MQ_SCREEN) {
      if (hasLevel) {
        screenLevelRef() = (uint8_t)level;
        refreshBacklightControl();
        qpSyncValues();
        saveSettings();
      }
      if (state == "OFF") {
        hidePanelNow();
        setManualDisplayOff(true);
      } else if (hasLevel || state == "ON") {
        deckPresenceWake();
      }
    } else if (ledSettings.enabled && ledPinValid()) {
      if (state == "OFF") ledSetHaLevel(0);
      else if (hasLevel) ledSetHaLevel(level);
      else if (state == "ON") ledSetHaLevel(LED_HA_LOCAL);
      qpSyncValues();
    }
  }
}
