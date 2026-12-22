// MQTT settings and loop-task handoff to the network worker.
#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <vector>

struct MqttSettings {
  bool enabled = false;
  String host, user, pass;
  String deviceName = "tactula";  // Home Assistant display name only, never identity/topic.
  uint16_t port = 1883;
  String prefix = "homeassistant";
};

// NVS and these entry points belong to the loop task.
void mqttBegin();
void mqttTick();
// Publish only firmware state; discard commands during exclusive OTA. Loop task only.
void mqttForegroundOtaTick();
const MqttSettings& mqttSettings();
bool mqttNormalize(MqttSettings& settings, String& error);
bool mqttSaveSettings(const MqttSettings& settings);
void mqttConfigJson(JsonObject out, bool includeHasPass);
void mqttStatusJson(JsonObject out);
// Read-only discovery identifier, stable after mqttBegin().
const char* mqttDeviceIdentifier();
// Session-task safe: one bounded, short-lived, non-retained reply; no retries.
bool mqttQueueVoiceReply(const char* text,size_t length);

enum MqttObject { MQ_SCREEN, MQ_PAGE, MQ_NIGHT, MQ_TOUCH, MQ_MESSAGE, MQ_LED, MQ_RSSI, MQ_IP, MQ_RESTART, MQ_NIGHT_BRIGHTNESS, MQ_FIRMWARE, MQ_SCREEN_BRIGHTNESS, MQ_VOICE_SPEAKER, MQ_VOICE_MIC, MQ_VOICE_CONTINUOUS, MQ_VOLUME, MQ_MIC_PGA, MQ_MIC_BOOST, MQ_MIC_SOURCE, MQ_COUNT, MQ_VOICE_SPEAK=MQ_COUNT, MQ_EXTENSION_COMMAND };
struct MqttSnapshot {
  String state[MQ_COUNT];
  std::vector<String> pages;
  String hostname, ip;
  bool led = false;
  bool voice = false;
  bool speaker = false;
  bool haInstall = false;
  String updateVersion;
  uint32_t rssiSeq = 0;
};
// UI bridge, called only by mqttTick after the compositor releases LVGL.
bool mqttUiReady();
void mqttUiSnapshot(MqttSnapshot& out);
void mqttUiCommand(MqttObject object, const String& payload);
// Companion confirmation is loop-owned. Acceptance is not a credential.
bool mqttUiCompanionPrompt(uint32_t remainingMs, const String& code);
void mqttUiCompanionCancel();
void mqttCompanionDecision(const char* decision);

// Worker-safe snapshot of paired gallery endpoint and credentials.
bool mqttCompanionGallery(String& host, String& device, String& key);

String mqttCompanionGeneration();
