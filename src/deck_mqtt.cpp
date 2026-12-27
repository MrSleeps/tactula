// Home Assistant discovery: network I/O on one worker, UI and NVS on the loop.
#include "deck_mqtt.h"
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
#include "deck_native.h"
#endif
#include "deck_page_capacity.h"
#include "deck_panel.h"
#include "deck_companion_crypto.h"
#include "deck_updates.h"
#include "agent.h"
#include "debug_log.h"
#include "runtime_diagnostics.h"
#include <atomic>
#include <esp_random.h>
#include <esp_timer.h>
#include <time.h>
#include "config.h"
#include "tactula_settings.h"
#include "psram_json.h"
#include <Preferences.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <esp_mac.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <utility>

namespace {
const char* const OBJECTS[] = {"screen", "page", "night", "touch", "message", "led", "rssi", "ip", "restart", "night_brightness", "firmware", "screen_brightness", "internal_speaker", "microphone", "continuous_conversation", "volume", "microphone_gain", "microphone_boost", "microphone_source"};
const char* const COMPONENTS[] = {"light", "select", "switch", "binary_sensor", "notify", "light", "sensor", "sensor", "button", "number", "update", "number", "switch", "switch", "switch", "number", "select", "number", "select"};
const char* const NAMES[] = {"Screen", "Page", "Night", "Touch", "Message", "LED", "RSSI", "IP", "Restart", "Night Brightness", "Firmware", "Screen Brightness", "Internal speaker", "Microphone", "Continuous conversation", "Volume", "Microphone gain", "Microphone boost", "Microphone source"};
struct Command { MqttObject object; String payload; uint32_t generation; String extension{}; };
MqttSettings s_settings, s_workerSettings;
MqttSnapshot s_snapshot;
// Active panel geometry, captured on the loop and copied under s_lock.
int s_displayWidth = 0, s_displayHeight = 0, s_displayRotation = 0;
SemaphoreHandle_t s_lock = nullptr;
TaskHandle_t s_task = nullptr;
// Sample the loop task from itself; never scan another live task stack.
std::atomic<uint32_t> s_loopStackMinimum{0};
std::vector<Command> s_commands;
String s_voiceReply;
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
std::vector<std::pair<String,String>> s_nativeStates;
uint32_t s_nativeStatesAt=0;
#endif
uint32_t s_voiceReplyAt=0,s_voiceReplyGeneration=0;
uint32_t s_generation = 1, s_snapshotVersion = 0;
String s_state = "off", s_error;
String s_id, s_deviceId;  // Immutable after mqttBegin; transport suffix remains s_id.
bool s_started = false;
uint32_t s_restartAt = 0;
// Protected by s_lock except the UI's local presentation flag.
struct PairRequest {
  String id; uint32_t deadline = 0; uint32_t generation = 0; String decision;
  String key, publicKey, code;
  bool secure = false, helloSent = false, acceptedSent = false, commit = false;
};
PairRequest s_pair;
String s_companionKey; // NVS loaded on loop, protected by s_lock at runtime.
// Companion's existing authenticated MQTT challenges are the liveness signal.
constexpr int64_t COMPANION_TIMEOUT_US = 120LL * 1000000;
int64_t s_companionLastSeenUs = 0; // Protected by s_lock; monotonic, not wall time.
String s_revokeKey;
String s_galleryHost, s_galleryGeneration;
time_t s_galleryStamp = 0;
bool s_pairShown = false;
String s_recentPair[8];
unsigned s_recentPairNext = 0;
uint32_t s_pairLastAt = 0;

void status(const char* state, const String& error = "") {
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_state = state;
  s_error = error;
  if (s_state != "connected") {s_companionLastSeenUs = 0;s_voiceReply="";}
  xSemaphoreGive(s_lock);
}

bool micObject(int i){return i>=MQ_MIC_PGA&&i<=MQ_MIC_SOURCE;}
bool voiceObject(int i){return (i>=MQ_VOICE_SPEAKER&&i<=MQ_VOICE_CONTINUOUS)||micObject(i);}
const char* const MIC_GAINS[]={"0","3","6","9","12","15","18","21","24","27","30","33","34.5","36","37.5"};
const char* const MIC_SOURCES[]={"Combined","Mic 1","Mic 2"};
// A passive speaker cannot be detected electrically by the S3 I2S driver;
// its local audio enable setting is the owner's declaration. Waveshare has
// a built-in speaker used by Voice Assist even if event sounds are disabled.
bool localSpeakerAvailable(){
#if defined(BOARD_IS_WAVESHARE_7B)
  return true;
#elif defined(BOARD_IS_JC8012P4A1C)
  return false; // no supported local playback driver on this board
#else
  return audioSettings.enabled;
#endif
}
bool objectAvailable(int i,const MqttSnapshot& snap){
  return (i!=MQ_LED||snap.led)&&(!voiceObject(i)||snap.voice)&&(i!=MQ_VOLUME||snap.speaker);
}
// HA may serialise a whole number as a decimal (e.g. 25.0). Accept only
// exact whole percentages, not partial strings, signs or fractional levels.
bool parseVolume(const String& payload,uint8_t& volume){
  if(!payload.length()||payload.length()>12)return false;
  unsigned value=0;size_t pos=0;
  while(pos<payload.length()&&payload[pos]>='0'&&payload[pos]<='9'){
    value=value*10+(payload[pos++]-'0');if(value>100)return false;
  }
  if(!pos)return false;
  if(pos<payload.length()){
    if(payload[pos++]!='.'||pos==payload.length())return false;
    while(pos<payload.length())if(payload[pos++]!='0')return false;
  }
  volume=static_cast<uint8_t>(value);return true;
}
bool commandObject(int i) { return i != MQ_TOUCH && i != MQ_RSSI && i != MQ_IP && i != MQ_FIRMWARE; }
String configTopic(const MqttSettings& cfg, int i) {
  return cfg.prefix + "/" + COMPONENTS[i] + "/" + s_deviceId + "/" + OBJECTS[i] + "/config";
}

// Streaming input lets PubSubClient deliver even a long message with its small buffer.
class MqttInput : public Stream {
 public:
  static constexpr size_t capacity = 2048;
  explicit MqttInput(uint8_t* buffer) : bounded(buffer) {}
  size_t length = 0;
  uint8_t* const bounded;
  void begin(const std::vector<String>& names) {
    pages = &names;
    matches = deck::pageMatchMask(names.size());
    length = 0;
  }
  size_t write(uint8_t c) override {
    for (size_t i = 0; pages && i < pages->size() && i < 32; i++) {
      const String& name = (*pages)[i];
      if (length >= name.length() || (uint8_t)name[length] != c) matches &= ~(1U << i);
    }
    if (length < capacity) bounded[length] = c;
    length++;
    return 1;
  }
  int page() const {
    for (size_t i = 0; pages && i < pages->size() && i < 32; i++)
      if ((matches & (1U << i)) && (*pages)[i].length() == length) return (int)i;
    return -1;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}
 private:
  const std::vector<String>* pages = nullptr;
  uint32_t matches = 0;
};

// Batch JSON writes without allocating a serialized discovery payload.
class MqttWriter {
 public:
  explicit MqttWriter(PubSubClient& client) : mqtt(client) {}
  size_t write(uint8_t c) {
    if (!ok) return 0;
    bytes[used++] = c;
    if (used == sizeof(bytes)) flush();
    return ok ? 1 : 0;
  }
  size_t write(const uint8_t* p, size_t n) {
    size_t done = 0;
    while (done < n && write(p[done])) done++;
    return done;
  }
  bool flush() {
    if (used && ok) ok = mqtt.write(bytes, used) == used;
    used = 0;
    return ok;
  }
 private:
  PubSubClient& mqtt;
  uint8_t bytes[128];
  size_t used = 0;
  bool ok = true;
};

void discoveryDevice(JsonObject device, const MqttSettings& cfg, const MqttSnapshot& snap) {
  device["identifiers"].to<JsonArray>().add(s_deviceId);
  // Device model/name are stable product branding; hostname is still used
  // for network reachability and the unique MQTT device ID differentiates decks.
  device["name"] = cfg.deviceName.length() ? cfg.deviceName : String(PRODUCT_NAME);
  // Waveshare also defines the legacy shared P4 guard; check it first.
#if defined(BOARD_IS_WAVESHARE_7B)
  device["manufacturer"] = "Waveshare";
  device["model"] = "tactula Waveshare ESP32-P4 7B";
#elif defined(BOARD_IS_JC8012P4A1C)
  device["manufacturer"] = "Guition";
  device["model"] = "tactula JC8012P4A1C";
#else
  device["manufacturer"] = "Guition";
  device["model"] = "tactula JC3248W535";
#endif
  device["sw_version"] = FW_VERSION;
  device["configuration_url"] = "http://" + snap.ip + "/";
}

bool discovery(PubSubClient& mqtt, const MqttSettings& cfg, const MqttSnapshot& snap, const String& base, const String& installTopic) {
  for (int i = 0; i < MQ_COUNT; i++) {
    const String topic = configTopic(cfg, i);
    if (!objectAvailable(i,snap)) {
      if (!mqtt.beginPublish(topic.c_str(), 0, true) || !mqtt.endPublish()) return false;
      continue;
    }
    JsonDocument doc(psramJson());
    doc["unique_id"] = s_deviceId + "_" + OBJECTS[i];
    doc["name"] = NAMES[i];
    doc["has_entity_name"] = true;
    doc["availability_topic"] = base + "/status";
    discoveryDevice(doc["device"].to<JsonObject>(), cfg, snap);
    if (i != MQ_MESSAGE && i != MQ_RESTART) doc["state_topic"] = base + "/" + OBJECTS[i] + "/state";
    if (commandObject(i)) doc["command_topic"] = base + "/" + OBJECTS[i] + "/set";
    if (i == MQ_SCREEN || i == MQ_LED) {
      doc["schema"] = "json";
      doc["brightness"] = true;
      doc["supported_color_modes"].to<JsonArray>().add("brightness");
    } else if (i == MQ_PAGE) {
      JsonArray options = doc["options"].to<JsonArray>();
      for (const String& name : snap.pages) options.add(name);
    } else if (i == MQ_VOLUME) {
      doc["min"] = 0;
      doc["max"] = 100;
      doc["step"] = 1;
      doc["mode"] = "slider";
      doc["unit_of_measurement"] = "%";
      doc["icon"] = "mdi:volume-high";
      doc["retain"] = false;
    } else if (i == MQ_NIGHT_BRIGHTNESS || i == MQ_SCREEN_BRIGHTNESS) {
      // Stored daytime and night levels are independent of screen power.
      doc["min"] = i == MQ_SCREEN_BRIGHTNESS ? 1 : 0;
      doc["max"] = 100;
      doc["step"] = 1;
      doc["mode"] = "slider";
      doc["unit_of_measurement"] = "%";
      doc["icon"] = "mdi:brightness-percent";
    } else if (micObject(i)) {
      doc["entity_category"]="config";doc["retain"]=false;doc["icon"]="mdi:microphone";
      if(i==MQ_MIC_BOOST){doc["min"]=0;doc["max"]=24;doc["step"]=1;doc["mode"]="slider";doc["unit_of_measurement"]="dB";}
      else {auto options=doc["options"].to<JsonArray>();if(i==MQ_MIC_PGA){for(auto gain:MIC_GAINS)options.add(gain);}else{for(auto source:MIC_SOURCES)options.add(source);}}
    } else if (voiceObject(i)) {
      doc["icon"] = i==MQ_VOICE_SPEAKER?"mdi:speaker":i==MQ_VOICE_MIC?"mdi:microphone":"mdi:message-processing-outline";
      doc["retain"] = false;
      doc["entity_category"] = "config";
    } else if (i == MQ_TOUCH) {
      doc["device_class"] = "occupancy";
    } else if (i == MQ_RSSI) {
      doc["device_class"] = "signal_strength";
      doc["unit_of_measurement"] = "dBm";
      doc["state_class"] = "measurement";
      doc["entity_category"] = "diagnostic";
    } else if (i == MQ_IP) {
      doc["entity_category"] = "diagnostic";
    } else if (i == MQ_FIRMWARE) {
      doc["device_class"] = "firmware";
      doc["entity_category"] = "config";
      doc["title"] = "Tactula firmware";
      if (snap.haInstall) {
        doc["command_topic"] = installTopic;
        doc["payload_install"] = "install:" + snap.updateVersion;
        doc["retain"] = false;
      }
    } else if (i == MQ_RESTART) {
      doc["device_class"] = "restart";
      doc["entity_category"] = "config";
      doc["payload_press"] = "PRESS";
    }
    if (doc.overflowed() || !mqtt.beginPublish(topic.c_str(), measureJson(doc), true)) return false;
    MqttWriter writer(mqtt);
    const size_t written = serializeJson(doc, writer);
    if (!writer.flush() || written != measureJson(doc) || !mqtt.endPublish()) return false;
  }
  return true;
}

// Diagnostics share one retained JSON sample; no additional MQTT snapshots,
// command subscriptions, worker tasks or per-tick String arrays.
constexpr uint32_t DIAGNOSTIC_INTERVAL_MS = 60000;
struct DiagnosticSensor {
  const char* key;
  const char* name;
  const char* unit;
  const char* deviceClass;
  const char* stateClass;
};
constexpr DiagnosticSensor DIAGNOSTICS[] = {
  {"internal_free", "Free internal RAM", "B", "data_size", "measurement"},
  {"internal_minimum", "Minimum free internal RAM", "B", "data_size", "measurement"},
  {"internal_largest", "Largest free internal RAM block", "B", "data_size", "measurement"},
  {"psram_free", "Free PSRAM", "B", "data_size", "measurement"},
  {"psram_minimum", "Minimum free PSRAM", "B", "data_size", "measurement"},
  {"psram_largest", "Largest free PSRAM block", "B", "data_size", "measurement"},
  {"allocation_failures", "Memory allocation failures", nullptr, nullptr, "total_increasing"},
  {"mqtt_stack_minimum", "MQTT stack headroom", "B", "data_size", "measurement"},
  {"loop_stack_minimum", "Main loop stack headroom", "B", "data_size", "measurement"},
  {"uptime", "Uptime", "s", "duration", "measurement"},
  {"reset_reason", "Last reset reason", nullptr, nullptr, nullptr},
};

bool publishJson(PubSubClient& mqtt, const String& topic, const JsonDocument& doc) {
  if (doc.overflowed()) return false;
  const size_t length = measureJson(doc);
  if (!mqtt.beginPublish(topic.c_str(), length, true)) return false;
  MqttWriter writer(mqtt);
  const size_t written = serializeJson(doc, writer);
  return writer.flush() && written == length && mqtt.endPublish();
}

bool diagnosticDiscovery(PubSubClient& mqtt, const MqttSettings& cfg,
                         const MqttSnapshot& snap, const String& base) {
  for (const auto& sensor : DIAGNOSTICS) {
    JsonDocument doc(psramJson());
    doc["unique_id"] = s_deviceId + "_" + sensor.key;
    doc["name"] = sensor.name;
    doc["has_entity_name"] = true;
    doc["entity_category"] = "diagnostic";
    doc["availability_topic"] = base + "/status";
    doc["state_topic"] = base + "/diagnostics/state";
    doc["value_template"] = String("{{ value_json.") + sensor.key + " }}";
    if (sensor.unit) doc["unit_of_measurement"] = sensor.unit;
    if (sensor.deviceClass) doc["device_class"] = sensor.deviceClass;
    if (sensor.stateClass) doc["state_class"] = sensor.stateClass;
    discoveryDevice(doc["device"].to<JsonObject>(), cfg, snap);
    const String topic = cfg.prefix + "/sensor/" + s_deviceId + "/" + sensor.key + "/config";
    if (!publishJson(mqtt, topic, doc)) return false;
  }
  return true;
}

bool publishDiagnostics(PubSubClient& mqtt, const String& base) {
  constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  constexpr uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  JsonDocument doc(psramJson());
  doc["internal_free"] = heap_caps_get_free_size(internal);
  doc["internal_minimum"] = heap_caps_get_minimum_free_size(internal);
  doc["internal_largest"] = heap_caps_get_largest_free_block(internal);
  doc["psram_free"] = heap_caps_get_free_size(external);
  doc["psram_minimum"] = heap_caps_get_minimum_free_size(external);
  doc["psram_largest"] = heap_caps_get_largest_free_block(external);
  doc["allocation_failures"] = heapAllocationFailureCount();
  doc["mqtt_stack_minimum"] = uxTaskGetStackHighWaterMark(nullptr);
  doc["loop_stack_minimum"] = s_loopStackMinimum.load(std::memory_order_relaxed);
  doc["uptime"] = static_cast<uint64_t>(esp_timer_get_time() / 1000000);
  doc["reset_reason"] = resetReasonName();
  return publishJson(mqtt, base + "/diagnostics/state", doc);
}

bool sameDiscovery(const MqttSnapshot& a, const MqttSnapshot& b) {
  return a.pages == b.pages && a.led == b.led && a.voice == b.voice && a.speaker == b.speaker && a.hostname == b.hostname && a.ip == b.ip &&
      a.haInstall == b.haInstall && a.updateVersion == b.updateVersion;
}

void task(void* arg) {
  WiFiClient socket;
  PubSubClient mqtt(socket);
  // The loop allocates this task-lifetime receive buffer in PSRAM.
  MqttInput input(static_cast<uint8_t*>(arg));
  mqtt.setStream(input);
  socket.setConnectionTimeout(5000);
  socket.setTimeout(5000);
  mqtt.setSocketTimeout(5);
  mqtt.setKeepAlive(30);
  MqttSettings cfg;
  MqttSnapshot snap;
  String sent[MQ_COUNT];
  uint32_t sentRssi = 0;
  uint32_t generation = 0, version = 0, retryAt = 0, backoff = 5000;
  bool replay = true, configs = true, wasConnected = false;
  bool diagnosticConfigs = true, diagnosticPublished = false;
  uint32_t lastDiagnosticAt = 0;
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  uint32_t lastNativeStateAt=0;
#endif
  const String base = "tactula/" + s_id;
  const String clientId = "tactula-" + s_id;
  const String availability = base + "/status";
  String installTopic;
  const String companionRequest = base + "/companion/pair/request";
  const String companionResponse = base + "/companion/pair/response";
  String pendingProbe, lastProbe, heartbeatNonce, heartbeatProof, displayProof, runtimeIp, runtimeProof;
  int heartbeatWidth = 0, heartbeatHeight = 0, heartbeatRotation = 0;
  uint32_t probeAt = 0;
  mqtt.setCallback([&](char* topic, uint8_t* payload, unsigned int length) {
    const String incoming(topic);
    length = input.length;
    if (incoming == companionRequest) {
      if (!length || length > 600) return;
      JsonDocument doc(psramJson());
      if (deserializeJson(doc, input.bounded, length) || !doc.is<JsonObject>()) return;
      if (!doc["version"].is<int>() || !doc["mode"].is<const char*>() ||
          !doc["request_id"].is<const char*>()) return;
      const int protocol = doc["version"].as<int>();
      const String id = doc["request_id"].as<const char*>();
      const String mode = doc["mode"].as<const char*>();
      if (id.length() != 32) return;
      for (size_t i = 0; i < id.length(); ++i) if (companionCrypto::nibble(id[i]) < 0) return;
      if (protocol == 2 && mode == "gallery_endpoint") {
        const String host = doc["host"] | "";
        const time_t stamp = doc["time"] | 0;
        const time_t now = time(nullptr);
        IPAddress ip;
        if (!ip.fromString(host.c_str()) || ip.toString() != host || now < 1700000000 ||
            stamp < now - 60 || stamp > now + 60) return;
        const String label = "gallery-endpoint:" + id + ":" + String((unsigned long)stamp) + ":" + host + ":9274";
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (stamp > s_galleryStamp && s_companionKey.length() == 64 &&
            companionCrypto::verify(s_companionKey,label.c_str(),String(doc["proof"] | ""))) {
          s_galleryHost = host;
          s_galleryStamp = stamp;
          const String generation = doc["generation"] | "";
          bool validGeneration = generation.length() == 64;
          for (size_t i = 0; i < generation.length(); ++i)
            if (companionCrypto::nibble(generation[i]) < 0) validGeneration = false;
          const String generationLabel = "gallery-generation:" + id + ":" + String((unsigned long)stamp) + ":" + generation;
          s_galleryGeneration = validGeneration && companionCrypto::verify(s_companionKey,generationLabel.c_str(),String(doc["generation_proof"] | "")) ? generation : String();
        }
        xSemaphoreGive(s_lock);
        return;
      }
      if (protocol == 2 && mode == "revoke") {
        if (!doc["proof"].is<const char*>()) return;
        const String label = "revoke:" + id;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_companionKey.length() == 64 && companionCrypto::verify(s_companionKey,label.c_str(),
            String(doc["proof"].as<const char*>()))) s_revokeKey = s_companionKey;
        xSemaphoreGive(s_lock);
        return;
      }
      if (protocol == 2 && mode == "heartbeat") {
        if (!doc["proof"].is<const char*>()) return;
        String key;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        key = s_companionKey;
        heartbeatWidth = s_displayWidth;
        heartbeatHeight = s_displayHeight;
        heartbeatRotation = s_displayRotation;
        xSemaphoreGive(s_lock);
        const String challenge = "challenge:" + id;
        if (key.length() == 64 && companionCrypto::verify(key,challenge.c_str(),
            String(doc["proof"].as<const char*>()))) {
          xSemaphoreTake(s_lock, portMAX_DELAY);
          if (key == s_companionKey && generation == s_generation && s_state == "connected")
            s_companionLastSeenUs = esp_timer_get_time();
          xSemaphoreGive(s_lock);
          const String responseLabel = "heartbeat:" + id;
          heartbeatNonce = id;
          heartbeatProof = companionCrypto::proof(key,responseLabel.c_str());
          const String displayLabel = "display:" + id + ":" + String(heartbeatWidth) + ":" + String(heartbeatHeight) + ":" + String(heartbeatRotation);
          displayProof = companionCrypto::proof(key,displayLabel.c_str());
          runtimeIp = WiFi.localIP().toString();
          const String runtimeLabel = "runtime:" + id + ":" + String(FW_VERSION) + ":" + runtimeIp;
          runtimeProof = companionCrypto::proof(key,runtimeLabel.c_str());
        }
        return;
      }
      if (protocol == 2 && mode == "commit") {
        if (!doc["proof"].is<const char*>()) return;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_pair.secure && s_pair.id == id && s_pair.generation == generation &&
            s_pair.decision == "accepted" && (int32_t)(millis()-s_pair.deadline)<0 &&
            companionCrypto::verify(s_pair.key,"commit",String(doc["proof"].as<const char*>())))
          s_pair.commit = true;
        xSemaphoreGive(s_lock);
        return;
      }
      if (!doc["expires_in"].is<int>()) return;
      const int ttl = doc["expires_in"].as<int>();
      if (ttl < 1 || ttl > 120) return;
      if ((protocol == 1 && mode == "confirm") || (protocol == 2 && mode == "pair")) {
        const bool secure = protocol == 2;
        if (secure && !doc["public"].is<const char*>()) return;
        const uint32_t now = millis();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        bool seen = false;
        for (const auto& old : s_recentPair) if (old == id) seen = true;
        const bool allowed = !seen && s_workerSettings.enabled && generation == s_generation &&
            !s_pair.id.length() && (!s_pairLastAt || now - s_pairLastAt >= 5000);
        if (allowed) {
          s_recentPair[s_recentPairNext++ % 8] = id;
          s_pairLastAt = now | 1;
        }
        xSemaphoreGive(s_lock);
        if (!allowed) return;
        PairRequest next;
        next.id = id;
        next.deadline = now + (uint32_t)ttl * 1000;
        next.generation = generation;
        next.secure = secure;
        if (secure && !companionCrypto::exchange(String(doc["public"].as<const char*>()),
            s_deviceId,id,next.publicKey,next.key,next.code)) return;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_workerSettings.enabled && generation == s_generation && !s_pair.id.length())
          s_pair = next;
        xSemaphoreGive(s_lock);
        return;
      }
      if (protocol != 1) return;
      if (mode != "probe" || id == lastProbe || pendingProbe.length()) return;
      if (probeAt && millis() - probeAt < 1000) return;
      pendingProbe = id;
      probeAt = millis() | 1;
      return;
    }
    if (incoming == cfg.prefix + "/status") {
      if (length == 6 && memcmp(input.bounded, "online", 6) == 0) {
        replay = configs = diagnosticConfigs = true;
        diagnosticPublished = false;
      }
      return;
    }
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    if(incoming==base+"/extensions/advanced-timers/mirror"){
      if(!length||length>MqttInput::capacity||memchr(input.bounded,0,length))return;
      String body;if(!body.concat((const char*)input.bounded,length))return;
      xSemaphoreTake(s_lock,portMAX_DELAY);
      if(s_workerSettings.enabled&&generation==s_generation&&s_commands.size()<8){
        // Keep only the latest projection; do not fill the command queue.
        auto old=std::find_if(s_commands.begin(),s_commands.end(),[](const Command& c){return c.object==MQ_EXTENSION_COMMAND&&c.extension=="@mirror";});
        if(old!=s_commands.end())old->payload=body;
        else s_commands.push_back({MQ_EXTENSION_COMMAND,body,generation,"@mirror"});
      }
      xSemaphoreGive(s_lock);return;
    }
    const String extensionPrefix=base+"/extensions/";
    if(incoming.startsWith(extensionPrefix)&&incoming.endsWith("/set")){
      const String id=incoming.substring(extensionPrefix.length(),incoming.length()-4);
      if(!id.length()||id.length()>31||id.indexOf('/')>=0||!length||length>512||memchr(input.bounded,0,length))return;
      String body;if(!body.concat((const char*)input.bounded,length))return;
      xSemaphoreTake(s_lock,portMAX_DELAY);
      if(s_workerSettings.enabled&&generation==s_generation&&s_commands.size()<8)s_commands.push_back({MQ_EXTENSION_COMMAND,body,generation,id});
      xSemaphoreGive(s_lock);return;
    }
#endif
    if(incoming==base+"/voice/speak"){
      if(!snap.voice||!length||length>MqttInput::capacity||memchr(input.bounded,0,length))return;
      String body;if(!body.concat((const char*)input.bounded,length))return;
      xSemaphoreTake(s_lock,portMAX_DELAY);
      if(s_workerSettings.enabled&&generation==s_generation&&s_commands.size()<8)s_commands.push_back({MQ_VOICE_SPEAK,body,generation});
      xSemaphoreGive(s_lock);return;
    }
    if (incoming == installTopic) {
      if (!snap.haInstall || length > 64) return;
      String text;
      text.concat((const char*)payload, length);
      if (text != "install:" + snap.updateVersion) return;
      xSemaphoreTake(s_lock, portMAX_DELAY);
      if (s_workerSettings.enabled && generation == s_generation && s_commands.size() < 8)
        s_commands.push_back({MQ_FIRMWARE, snap.updateVersion, generation});
      xSemaphoreGive(s_lock);
      return;
    }
    for (int i = 0; i < MQ_COUNT; i++) {
      if (!commandObject(i) || incoming != base + "/" + OBJECTS[i] + "/set") continue;
      if((voiceObject(i)||i==MQ_VOLUME)&&!objectAvailable(i,snap))return;
      String text;
      if (i == MQ_PAGE) {
        const int page = input.page();
        if (page < 0) return;
        text = snap.pages[page];
      } else {
        if (i != MQ_MESSAGE && length > 256) return;
        // Keep complete structured messages; never parse a truncated JSON object.
        if (i == MQ_MESSAGE && length > 600) {
          debugSerial.println("Notification: MQTT payload too long"); return;
        }
        text.concat((const char*)input.bounded, length);
      }
      xSemaphoreTake(s_lock, portMAX_DELAY);
      if (s_workerSettings.enabled && generation == s_generation && s_commands.size() < 8)
        s_commands.push_back({(MqttObject)i, text, generation});
      xSemaphoreGive(s_lock);
      return;
    }
  });
  bool bufferReady = mqtt.setBufferSize(768);
  uint32_t lastStackLog = 0;
  for (;;) {
    const uint32_t now = millis();
    if (debugLogActive() && (!lastStackLog || now - lastStackLog >= 60000)) {
      lastStackLog = now | 1;
      debugSerial.printf("MQTT: worker stack minimum free=%u bytes\n",
                         (unsigned)uxTaskGetStackHighWaterMark(nullptr));
    }
    bool changed = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (generation != s_generation) {
      cfg = s_workerSettings;
      generation = s_generation;
      changed = true;
    }
    if (version != s_snapshotVersion) {
      configs = configs || !sameDiscovery(snap, s_snapshot);
      snap = s_snapshot;
      version = s_snapshotVersion;
    }
    xSemaphoreGive(s_lock);
    if (changed) {
      if (mqtt.connected()) {
        mqtt.publish(availability.c_str(), "offline", true);
        mqtt.disconnect();
      }
      socket.stop();
      mqtt.setServer(cfg.host.c_str(), cfg.port);
      retryAt = 0;
      backoff = 5000;
      wasConnected = false;
      replay = configs = true;
      status(cfg.enabled ? "connecting" : "off");
    }
    if (!cfg.enabled) {
      vTaskDelay(pdMS_TO_TICKS(100));
      continue;
    }
    if (WiFi.status() != WL_CONNECTED) {
      socket.stop();
      wasConnected = false;
      status("connecting", "Waiting for WiFi");
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }
    if (!mqtt.connected()) {
      if (wasConnected) {
        status("error", "Broker connection lost");
        retryAt = millis() + backoff;
        backoff = min(backoff * 2, (uint32_t)60000);
        wasConnected = false;
      }
      if (retryAt && (int32_t)(millis() - retryAt) < 0) {
        vTaskDelay(pdMS_TO_TICKS(100));
        continue;
      }
      status("connecting");
      if (!bufferReady) bufferReady = mqtt.setBufferSize(768);
      bool ok = bufferReady && mqtt.connect(clientId.c_str(), cfg.user.length() ? cfg.user.c_str() : nullptr,
                                            cfg.user.length() ? cfg.pass.c_str() : nullptr,
                                            availability.c_str(), 0, true, "offline");
      // Fresh command topic on every broker connection: an old retained
      // install payload cannot be replayed after reconnect or reboot.
      char nonce[17];
      snprintf(nonce, sizeof(nonce), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
      installTopic = base + "/firmware/install/" + nonce;
      pendingProbe = "";
      heartbeatNonce = heartbeatProof = "";
      if (ok) ok = mqtt.subscribe(installTopic.c_str());
      if (ok) ok = mqtt.subscribe(companionRequest.c_str());
      if (ok) ok = mqtt.subscribe((base+"/voice/speak").c_str());
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
      if (ok) ok = mqtt.subscribe((base+"/extensions/+/set").c_str());
      if (ok) ok = mqtt.subscribe((base+"/extensions/advanced-timers/mirror").c_str());
#endif
      if (ok) ok = mqtt.subscribe((cfg.prefix + "/status").c_str());
      for (int i = 0; i < MQ_COUNT && ok; i++)
        if (commandObject(i)) ok = mqtt.subscribe((base + "/" + OBJECTS[i] + "/set").c_str());
      // Remove the old retained discovery records for this physical device before
      // advertising its renamed identity. Repeat on reconnect for safe retries.
      for (int i = 0; i < MQ_COUNT && ok; ++i) {
        const String legacyTopic = cfg.prefix + "/" + COMPONENTS[i] + "/touchdeck_" + s_id + "/" + OBJECTS[i] + "/config";
        ok = mqtt.beginPublish(legacyTopic.c_str(), 0, true) && mqtt.endPublish();
      }
      if (ok) ok = mqtt.publish(availability.c_str(), "online", true);
      if (!ok) {
        status("error", bufferReady ? String("MQTT connection failed (") + mqtt.state() + ")" : String("MQTT buffer allocation failed"));
        socket.stop();
        retryAt = millis() + backoff;
        backoff = min(backoff * 2, (uint32_t)60000);
        continue;
      }
      wasConnected = true;
      backoff = 5000;
      replay = configs = diagnosticConfigs = true;
      diagnosticPublished = false;
      status("connected");
    }
    input.begin(snap.pages);
    if (!mqtt.loop()) continue;
    // Replies are events, not state: take once, never replay or retain.
    String voiceReply;
    xSemaphoreTake(s_lock,portMAX_DELAY);
    if(s_voiceReply.length()){
      if(snap.voice&&s_voiceReplyGeneration==generation&&millis()-s_voiceReplyAt<2000)voiceReply=std::move(s_voiceReply);
      s_voiceReply="";
    }
    xSemaphoreGive(s_lock);
    if(voiceReply.length()){
      const String topic=base+"/voice/reply";
      if(!mqtt.beginPublish(topic.c_str(),voiceReply.length(),false)||
         mqtt.write((const uint8_t*)voiceReply.c_str(),voiceReply.length())!=voiceReply.length()||!mqtt.endPublish()){
        socket.stop();status("error","Voice reply publish failed");continue;
      }
    }
    if (pendingProbe.length()) {
      JsonDocument response(psramJson());
      response["version"] = 1;
      response["request_id"] = pendingProbe;
      response["mode"] = "probe";
      response["status"] = "received";
      response["device_id"] = s_deviceId;
      String body;
      if (!response.overflowed()) serializeJson(response, body);
      if (body.length() && mqtt.publish(companionResponse.c_str(), body.c_str(), false))
        lastProbe = pendingProbe;
      pendingProbe = "";
    }
    if (heartbeatNonce.length() && heartbeatProof.length() == 64) {
      JsonDocument response(psramJson());
      response["version"] = 2;
      response["request_id"] = heartbeatNonce;
      response["mode"] = "heartbeat";
      response["status"] = "online";
      response["device_id"] = s_deviceId;
      response["proof"] = heartbeatProof;
      if (heartbeatWidth > 0 && heartbeatHeight > 0 && displayProof.length() == 64) {
        JsonObject display = response["display"].to<JsonObject>();
        display["width"] = heartbeatWidth;
        display["height"] = heartbeatHeight;
        display["rotation"] = heartbeatRotation;
        display["orientation"] = heartbeatWidth > heartbeatHeight ? "landscape" : heartbeatWidth < heartbeatHeight ? "portrait" : "square";
        display["proof"] = displayProof;
      }
      if (runtimeProof.length() == 64) {
        JsonObject runtime = response["runtime"].to<JsonObject>();
        runtime["firmware"] = FW_VERSION;
        runtime["ip"] = runtimeIp;
        runtime["proof"] = runtimeProof;
      }
      String body;
      if (!response.overflowed()) serializeJson(response, body);
      if (body.length()) mqtt.publish(companionResponse.c_str(), body.c_str(), false);
      heartbeatNonce = heartbeatProof = "";
    }
    PairRequest decision;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_pair.generation == generation && s_pair.id.length()) {
      // Expire any unfinished secure exchange, including an accepted request
      // which never received its authenticated commit.
      if ((int32_t)(millis()-s_pair.deadline)>=0 && s_pair.decision != "saving" && s_pair.decision != "saved" &&
          s_pair.decision != "declined" && s_pair.decision != "error") {
        s_pair.decision = "expired"; s_pair.commit = false;
      }
      decision = s_pair;
    }
    xSemaphoreGive(s_lock);
    if (decision.id.length()) {
      const bool hello = decision.secure && !decision.helloSent && !decision.decision.length();
      const bool terminal = decision.decision.length() && decision.decision != "saving" && (!decision.secure || decision.decision != "accepted");
      const bool acceptance = decision.secure && decision.decision == "accepted" && !decision.acceptedSent;
      if (hello || terminal || acceptance) {
        const String state = hello ? String("hello") : decision.decision;
        JsonDocument response(psramJson());
        response["version"] = decision.secure ? 2 : 1;
        response["request_id"] = decision.id;
        response["mode"] = decision.secure ? "pair" : "confirm";
        response["status"] = state;
        response["device_id"] = s_deviceId;
        if (hello) response["public"] = decision.publicKey;
        else if (decision.secure) response["proof"] = companionCrypto::proof(decision.key,
            state == "accepted" ? "accept" : state.c_str());
        String body;
        if (!response.overflowed()) serializeJson(response, body);
        if (body.length() && mqtt.publish(companionResponse.c_str(), body.c_str(), false)) {
          xSemaphoreTake(s_lock, portMAX_DELAY);
          if (s_pair.id == decision.id && s_pair.generation == generation) {
            if (hello) s_pair.helloSent = true;
            else if (acceptance) s_pair.acceptedSent = true;
            else s_pair = PairRequest();
          }
          xSemaphoreGive(s_lock);
        }
      }
    }
    if (configs) replay = true;
    bool ok = !configs || discovery(mqtt, cfg, snap, base, installTopic);
    if (ok) configs = false;
    if (ok && diagnosticConfigs) {
      ok = diagnosticDiscovery(mqtt, cfg, snap, base);
      if (ok) diagnosticConfigs = false;
    }
    for (int i = 0; i < MQ_COUNT && ok; i++) {
      if (i == MQ_MESSAGE || i == MQ_RESTART || !objectAvailable(i,snap)) continue;
      if (replay || snap.state[i] != sent[i] || (i == MQ_RSSI && snap.rssiSeq != sentRssi)) {
        const String topic = base + "/" + OBJECTS[i] + "/state";
        const String& value = snap.state[i];
        ok = mqtt.beginPublish(topic.c_str(), value.length(), true);
        if (ok) ok = mqtt.write((const uint8_t*)value.c_str(), value.length()) == value.length() && mqtt.endPublish();
      }
    }
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    // Non-retained heartbeat. A stopped module/OTA cannot leave stale state
    // looking live; clients expire records if heartbeats cease.
    if(ok&&(replay||millis()-lastNativeStateAt>=2000)){
      std::vector<std::pair<String,String>> states;
      xSemaphoreTake(s_lock,portMAX_DELAY);
      if(millis()-s_nativeStatesAt<1500)states=s_nativeStates;
      xSemaphoreGive(s_lock);
      for(const auto& state:states){
        const String topic=base+"/extensions/"+state.first+"/state";
        const String& body=state.second;
        ok=mqtt.beginPublish(topic.c_str(),body.length(),false)&&
          mqtt.write((const uint8_t*)body.c_str(),body.length())==body.length()&&mqtt.endPublish();
        if(!ok)break;
      }
      lastNativeStateAt=millis();
    }
#endif
    if (ok && (!diagnosticPublished || millis() - lastDiagnosticAt >= DIAGNOSTIC_INTERVAL_MS)) {
      ok = publishDiagnostics(mqtt, base);
      if (ok) { lastDiagnosticAt = millis(); diagnosticPublished = true; }
    }
    if (ok) {
      for (int i = 0; i < MQ_COUNT; i++) sent[i] = snap.state[i];
      sentRssi = snap.rssiSeq;
      replay = false;
    } else {
      // A partial streamed packet cannot be reused; the next connection replays it.
      socket.stop();
      status("error", "MQTT publish failed");
    }
    vTaskDelay(pdMS_TO_TICKS(25));
  }
}
}  // namespace

const MqttSettings& mqttSettings() { return s_settings; }

bool mqttNormalize(MqttSettings& cfg, String& error) {
  cfg.deviceName.trim();
  if (!cfg.deviceName.length()) cfg.deviceName = PRODUCT_NAME;
  if (cfg.deviceName.length() > 48) { error = "Home Assistant device name must be 48 characters or fewer"; return false; }
  for (size_t i = 0; i < cfg.deviceName.length(); ++i) {
    const uint8_t c = cfg.deviceName[i];
    if (c < 32 || c == 127) { error = "Device name cannot include control characters"; return false; }
  }
  cfg.host.trim();
  if (cfg.host.startsWith("mqtt://")) cfg.host.remove(0, 7);
  const int colon = cfg.host.indexOf(':');
  if (colon >= 0) {
    const String port = cfg.host.substring(colon + 1);
    bool digits = port.length() > 0 && port.length() <= 5;
    for (size_t i = 0; i < port.length(); i++) digits = digits && isDigit(port[i]);
    if (!digits || port.toInt() < 1 || port.toInt() > 65535) { error = "Invalid MQTT port"; return false; }
    cfg.port = (uint16_t)port.toInt();
    cfg.host.remove(colon);
  }
  cfg.host.toLowerCase();
  if (cfg.host.length() > 63 || (cfg.enabled && !cfg.host.length()) || !cfg.port) {
    error = "MQTT needs a broker host (up to 63 characters) and port 1..65535";
    return false;
  }
  for (size_t i = 0; i < cfg.host.length(); i++) {
    const char c = cfg.host[i];
    if (!isAlphaNumeric(c) && c != '.' && c != '-' && c != '_') { error = "Invalid MQTT broker host"; return false; }
  }
  cfg.prefix.trim();
  while (cfg.prefix.endsWith("/")) cfg.prefix.remove(cfg.prefix.length() - 1);
  if (!cfg.prefix.length()) cfg.prefix = "homeassistant";
  if (cfg.user.length() > 127 || cfg.pass.length() > 127 || cfg.prefix.length() > 127) {
    error = "MQTT username, password and prefix must be at most 127 bytes";
    return false;
  }
  for (size_t i = 0; i < cfg.prefix.length(); i++) {
    const uint8_t c = cfg.prefix[i];
    if (c <= 32 || c >= 127 || c == '+' || c == '#') { error = "Invalid MQTT discovery prefix"; return false; }
  }
  return true;
}

void mqttBegin() {
  Preferences prefs;
  if (prefs.begin("deckmqtt", true)) {
    s_settings.enabled = prefs.getBool("en", false);
    s_settings.host = prefs.getString("host", "");
    s_settings.port = prefs.getUShort("port", 1883);
    s_settings.user = prefs.getString("user", "");
    s_settings.pass = prefs.getString("pass", "");
    s_settings.prefix = prefs.getString("prefix", "homeassistant");
    s_settings.deviceName = prefs.getString("name", PRODUCT_NAME);
    prefs.end();
  }
  String error;
  if (!mqttNormalize(s_settings, error)) s_settings = MqttSettings();
  uint8_t mac[6] = {};
#if defined(BOARD_IS_JC8012P4A1C)
  // The P4 has no native Wi-Fi MAC. Use its stable factory identity,
  // even if the hosted C6 is offline when MQTT starts.
  esp_efuse_mac_get_default(mac);
#else
  esp_read_mac(mac, ESP_MAC_WIFI_STA);
#endif
  char id[7];
  snprintf(id, sizeof(id), "%02x%02x%02x", mac[3], mac[4], mac[5]);
  s_id = id;
  s_deviceId = "tactula_" + s_id;
  // Load only the Companion-specific record; never expose the key in JSON.
  if (prefs.begin("tactula_comp", true)) {
    const String stored = prefs.getString("pair", "");
    prefs.end();
    uint8_t decoded[32] = {};
    if (stored.length() == 97 && stored[32] == ':' &&
        companionCrypto::decode(stored.substring(33), decoded, sizeof(decoded)))
      s_companionKey = stored.substring(33);
    mbedtls_platform_zeroize(decoded, sizeof(decoded));
  }
  s_lock = xSemaphoreCreateMutex();
  s_workerSettings = s_settings;
  s_started = true;
}

bool mqttSaveSettings(const MqttSettings& settings) {
  MqttSettings next = settings;
  String error;
  if (!mqttNormalize(next, error)) return false;
  Preferences prefs;
  if (!prefs.begin("deckmqtt", false)) return false;
  auto putText = [&](const char* key, const String& value) {
    if (!value.length()) return !prefs.isKey(key) || prefs.remove(key);
    return prefs.putString(key, value) == value.length();
  };
  bool ok = prefs.putBool("en", next.enabled) && putText("host", next.host) &&
            prefs.putUShort("port", next.port) && putText("user", next.user) &&
            putText("pass", next.pass) && putText("prefix", next.prefix) &&
            putText("name", next.deviceName);
  prefs.end();
  if (!ok) return false;
  s_settings = next;
  if (s_lock) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_workerSettings = next;
    s_generation++;
    s_companionLastSeenUs = 0;
    s_commands.clear();s_voiceReply="";
    s_pair = PairRequest();
    s_revokeKey = "";
    s_state = next.enabled ? "connecting" : "off";
    s_error = "";
    xSemaphoreGive(s_lock);
  }
  return true;
}

void mqttConfigJson(JsonObject out, bool includeHasPass) {
  out["enabled"] = s_settings.enabled;
  out["host"] = s_settings.host;
  out["port"] = s_settings.port;
  out["user"] = s_settings.user;
  out["prefix"] = s_settings.prefix;
  out["deviceName"] = s_settings.deviceName;
  if (includeHasPass) out["has_pass"] = s_settings.pass.length() > 0;
}

// Initialized once by mqttBegin; stable for the lifetime of this boot.
const char* mqttDeviceIdentifier() { return s_deviceId.c_str(); }
bool mqttQueueVoiceReply(const char* text,size_t length){
  if(!s_lock||!text||!length||length>4095||memchr(text,0,length))return false;
  String body;if(!body.concat(text,length))return false;
  xSemaphoreTake(s_lock,portMAX_DELAY);
  const bool ok=s_workerSettings.enabled&&s_state=="connected"&&!s_voiceReply.length();
  if(ok){s_voiceReply=std::move(body);s_voiceReplyAt=millis();s_voiceReplyGeneration=s_generation;}
  xSemaphoreGive(s_lock);return ok;
}

void mqttStatusJson(JsonObject out) {
  if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
  out["state"] = !s_settings.enabled ? String("off") : !s_lock ? String("error") : s_state;
  out["error"] = s_lock ? s_error : String("MQTT mutex allocation failed");
  out["broker"] = s_settings.host + ":" + s_settings.port;
  out["device_identifier"] = s_deviceId;
  const bool paired = s_companionKey.length() == 64;
  out["companion_paired"] = paired;
  const bool seen = s_companionLastSeenUs > 0;
  const int64_t ageUs = seen ? esp_timer_get_time() - s_companionLastSeenUs : 0;
  const bool online = paired && s_settings.enabled && s_lock && s_state == "connected" &&
      seen && ageUs >= 0 && ageUs < COMPANION_TIMEOUT_US;
  out["companion_connected"] = online;
  if (paired && seen && ageUs >= 0) out["companion_last_seen_s"] = ageUs / 1000000;
  if (s_lock) xSemaphoreGive(s_lock);
}

void mqttCompanionDecision(const char* decision) {
  if (!s_lock) return;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  if (s_pair.id.length() && s_pair.generation == s_generation && !s_pair.decision.length()) {
    s_pair.decision = (int32_t)(millis() - s_pair.deadline) >= 0 ? "expired" : decision;
  }
  xSemaphoreGive(s_lock);
  s_pairShown = false;
}

static void fillFirmwareState(MqttSnapshot& snap) {
  // Native Home Assistant update entity, no YAML or custom component needed.
  const auto fw = firmwareUpdate::snapshot();
  const bool offer = fw.checksEnabled && fw.available && fw.version[0];
  snap.updateVersion = offer ? String(fw.version) : String(FW_VERSION);
  snap.haInstall = fw.allowHaUpdates && offer;
#if defined(TACTULA_DEV_UPDATE_SIMULATION) && TACTULA_DEV_UPDATE_SIMULATION
  snap.haInstall = false;
#endif
  JsonDocument update(psramJson());
  update["installed_version"] = FW_VERSION;
  update["latest_version"] = snap.updateVersion;
  update["release_url"] = offer ? String("https://github.com/MrSleeps/tactula/releases/tag/") + fw.version :
      String("https://github.com/MrSleeps/tactula/releases");
  update["in_progress"] = fw.remoteInstalling;
  if (fw.remoteInstalling && fw.totalBytes) {
    const unsigned percent = fw.staged ? 100 : (unsigned)((uint64_t)fw.downloadedBytes * 100 / fw.totalBytes);
    update["update_percentage"] = std::min(percent, 100U);
  } else update["update_percentage"] = nullptr;
  update["release_summary"] = fw.error[0] ? String(fw.error) :
      offer ? String("Verified compatible Tactula firmware available.") :
      String("No newer verified compatible firmware currently offered.");
  if (!update.overflowed()) {
    String json;
    serializeJson(update, json);
    snap.state[MQ_FIRMWARE] = json;
  }
}

void mqttForegroundOtaTick() {
  if (!s_started || !s_lock || !s_settings.enabled) return;
  static uint32_t last = 0;
  const uint32_t now = millis();
  xSemaphoreTake(s_lock, portMAX_DELAY);
  s_commands.clear(); // do not replay stale restart/voice/control commands after OTA
  xSemaphoreGive(s_lock);
  if (last && now - last < 250) return;
  last = now;
  MqttSnapshot fw;
  fillFirmwareState(fw);
  xSemaphoreTake(s_lock, portMAX_DELAY);
  if (fw.state[MQ_FIRMWARE].length() &&
      (s_snapshot.state[MQ_FIRMWARE] != fw.state[MQ_FIRMWARE] ||
       s_snapshot.haInstall != fw.haInstall || s_snapshot.updateVersion != fw.updateVersion)) {
    s_snapshot.state[MQ_FIRMWARE] = fw.state[MQ_FIRMWARE];
    s_snapshot.haInstall = fw.haInstall;
    s_snapshot.updateVersion = fw.updateVersion;
    ++s_snapshotVersion;
  }
  xSemaphoreGive(s_lock);
}

void mqttTick() {
  if (!s_started || !s_lock) return;
  if (s_restartAt && (int32_t)(millis() - s_restartAt) >= 0) ESP.restart();
  // The loop owns NVS. Ignore delayed revocation of a replaced key.
  String revoke;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  if (s_revokeKey.length() && s_revokeKey == s_companionKey) revoke = s_revokeKey;
  s_revokeKey = "";
  xSemaphoreGive(s_lock);
  if (revoke.length()) {
    Preferences prefs;
    if (prefs.begin("tactula_comp",false)) {
      const bool removed = !prefs.isKey("pair") || prefs.remove("pair");
      prefs.end();
      if (removed) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_companionKey == revoke) { s_companionKey = ""; s_companionLastSeenUs = 0; s_galleryHost = ""; s_galleryGeneration = ""; s_galleryStamp = 0; }
        xSemaphoreGive(s_lock);
      }
    }
  }
  // Never call LVGL from the MQTT worker or while the compositor owns it.
  if (mqttUiReady()) {
    PairRequest pair;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    pair = s_pair;
    xSemaphoreGive(s_lock);
    if (pair.secure && pair.commit && pair.decision == "accepted" &&
        pair.generation == s_generation && (int32_t)(millis()-pair.deadline)<0) {
      // Reserve the commit while NVS is written; the worker must not expire
      // or publish a terminal result during the write.
      xSemaphoreTake(s_lock, portMAX_DELAY);
      const bool current = s_pair.id == pair.id && s_pair.commit && s_pair.decision == "accepted" &&
          (int32_t)(millis()-s_pair.deadline)<0;
      if (current) s_pair.decision = "saving";
      xSemaphoreGive(s_lock);
      if (!current) return;
      Preferences prefs;
      const String value = pair.id + ":" + pair.key;
      bool saved = false;
      if (prefs.begin("tactula_comp",false)) {
        saved = prefs.putString("pair",value) == value.length();
        prefs.end();
      }
      xSemaphoreTake(s_lock, portMAX_DELAY);
      if (s_pair.id == pair.id && s_pair.generation == s_generation) {
        if (saved) { s_companionKey = pair.key; s_companionLastSeenUs = 0; s_galleryHost = ""; s_galleryGeneration = ""; s_galleryStamp = 0; }
        s_pair.decision = saved ? "saved" : "error";
        s_pair.commit = false;
      }
      xSemaphoreGive(s_lock);
    }
    if (!s_settings.enabled || !pair.id.length() || pair.decision.length() ||
        pair.generation != s_generation) {
      if (s_pairShown) mqttUiCompanionCancel();
      s_pairShown = false;
    } else if ((int32_t)(millis() - pair.deadline) >= 0) {
      mqttCompanionDecision("expired");
      mqttUiCompanionCancel();
    } else if (!s_pairShown && (!pair.secure || pair.helloSent)) {
      s_pairShown = mqttUiCompanionPrompt(pair.deadline - millis(), pair.code);
    }
  }
  if (!s_settings.enabled) return;
  for (int i = 0; i < 8; i++) {
    Command cmd;
    const bool uiReady=mqttUiReady();
    xSemaphoreTake(s_lock, portMAX_DELAY);
    // Voice privacy and volume controls do not depend on LVGL ownership.
    auto it=uiReady?s_commands.begin():std::find_if(s_commands.begin(),s_commands.end(),[](const Command& c){return voiceObject(c.object)||c.object==MQ_VOLUME||c.object==MQ_VOICE_SPEAK||c.object==MQ_EXTENSION_COMMAND;});
    const bool have=it!=s_commands.end();
    if(have){cmd=*it;s_commands.erase(it);}
    xSemaphoreGive(s_lock);
    if (!have) break;
    if (cmd.generation != s_generation) continue;
    if (cmd.object == MQ_RESTART) {
      if (cmd.payload == "PRESS" && !s_restartAt) s_restartAt = millis() + 500;
    } else if (cmd.object == MQ_FIRMWARE) {
      if (s_restartAt || !firmwareUpdate::requestInstallFromHa(cmd.payload.c_str()))
        debugSerial.println("OTA: ignored unavailable or unauthorised MQTT install request");
      else {
        // The next main-loop pass enters exclusive OTA mode. Do not execute
        // another queued command or collect a normal dashboard snapshot.
        mqttForegroundOtaTick();
        return;
      }
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    } else if(cmd.object==MQ_EXTENSION_COMMAND){
      JsonDocument doc(psramJson());const time_t now=time(nullptr);
      if(cmd.extension=="@mirror"){
        if(!deserializeJson(doc,cmd.payload)&&doc["sent_at"].is<uint32_t>()&&now>=1700000000){
          const int64_t age=int64_t(now)-int64_t(doc["sent_at"].as<uint32_t>());
          if(age>=-5&&age<6)deck::nativeSetTimerMirrors(cmd.payload);
        }
        continue;
      }
      if(deserializeJson(doc,cmd.payload)||!doc.is<JsonObject>()||!doc["action"].is<const char*>()||
         !doc["sent_at"].is<uint32_t>()||now<1700000000)continue;
      const int64_t age=int64_t(now)-int64_t(doc["sent_at"].as<uint32_t>());
      if(age < -5 || age >= 15)continue;
      if((!doc["text"].isNull()&&!doc["text"].is<const char*>())||
         (!doc["number"].isNull()&&!doc["number"].is<uint32_t>()))continue;
      const JsonString action=doc["action"].as<JsonString>();
      const JsonString value=doc["text"].as<JsonString>();
      if(action.size()>31||action.size()!=strlen(action.c_str())||
         (!value.isNull()&&(value.size()>128||value.size()!=strlen(value.c_str()))))continue;
      if(!deck::nativeQueueMqttCommand(cmd.extension,action.c_str(),value.isNull()?"":value.c_str(),doc["number"]|uint32_t(0)))
        debugSerial.println("Extension MQTT: unavailable or queue full");
#endif
    } else if(cmd.object==MQ_VOICE_SPEAK){
      JsonDocument doc(psramJson());const time_t now=time(nullptr);
      if(deserializeJson(doc,cmd.payload)||!doc.is<JsonObject>()||!doc["text"].is<const char*>()||!doc["sent_at"].is<uint32_t>()||now<1700000000)continue;
      const int64_t age=int64_t(now)-int64_t(doc["sent_at"].as<uint32_t>());
      if(age < -5 || age >= 60)continue;
      String text=doc["text"].as<const char*>();text.trim();
      if(!agentQueueAnnouncement(text,uint32_t(60-(age>0?age:0))*1000))debugSerial.println("Voice MQTT: announcement unavailable or queue full");
    } else if(cmd.object==MQ_VOLUME){
      uint8_t volume=0;
      if(localSpeakerAvailable()&&parseVolume(cmd.payload,volume)&&!saveAudioVolume(volume))
        debugSerial.println("Audio MQTT: volume could not be saved");
    } else if(micObject(cmd.object)){
      uint8_t pga,boost,source;agentMicSettings(pga,boost,source);bool valid=false;
      if(cmd.object==MQ_MIC_BOOST){valid=parseVolume(cmd.payload,boost)&&boost<=24;}
      else if(cmd.object==MQ_MIC_PGA){for(uint8_t i=0;i<15;++i)if(cmd.payload==MIC_GAINS[i]){pga=i;valid=true;break;}}
      else{for(uint8_t i=0;i<3;++i)if(cmd.payload==MIC_SOURCES[i]){source=i;valid=true;break;}}
      String error;if(valid&&!agentSetMicSettings(pga,boost,source,error))debugSerial.printf("Voice MQTT: %s\n",error.c_str());
    } else if(voiceObject(cmd.object)){
      if(cmd.payload!="ON"&&cmd.payload!="OFF")continue;
      String error;
      const auto control=cmd.object==MQ_VOICE_SPEAKER?VOICE_INTERNAL_SPEAKER:cmd.object==MQ_VOICE_MIC?VOICE_MICROPHONE:VOICE_CONTINUOUS;
      if(!agentVoiceSetControl(control,cmd.payload=="ON",error))debugSerial.printf("Voice MQTT: %s\n",error.c_str());
    } else mqttUiCommand(cmd.object, cmd.payload);
  }
  static uint32_t last = 0, lastRssi = 0, rssiSeq = 0;
  static uint32_t lastLoopStackSample = 0;
  static bool loopStackSampled = false;
  static String rssi;
  const uint32_t now = millis();
  if (last && now - last < 250) return;
  last = now;
  if (!loopStackSampled || now - lastLoopStackSample >= DIAGNOSTIC_INTERVAL_MS) {
    s_loopStackMinimum.store(uxTaskGetStackHighWaterMark(nullptr), std::memory_order_relaxed);
    lastLoopStackSample = now;
    loopStackSampled = true;
  }
  MqttSnapshot snap;
  mqttUiSnapshot(snap);
  snap.speaker=localSpeakerAvailable();
  if(snap.speaker)snap.state[MQ_VOLUME]=String(audioSettings.volume);
  snap.voice=agentVoiceControlsSupported();
  if(snap.voice){
    snap.state[MQ_VOICE_SPEAKER]=agentVoiceControlState(VOICE_INTERNAL_SPEAKER)?"ON":"OFF";
    snap.state[MQ_VOICE_MIC]=agentVoiceControlState(VOICE_MICROPHONE)?"ON":"OFF";
    snap.state[MQ_VOICE_CONTINUOUS]=agentVoiceControlState(VOICE_CONTINUOUS)?"ON":"OFF";
    uint8_t pga,boost,source;agentMicSettings(pga,boost,source);
    snap.state[MQ_MIC_PGA]=MIC_GAINS[pga];snap.state[MQ_MIC_BOOST]=String(boost);snap.state[MQ_MIC_SOURCE]=MIC_SOURCES[source];
  }
  const int displayWidth = deck::logicalW(), displayHeight = deck::logicalH(), displayRotation = deck::panelRotation();
  snap.hostname = netSettings.hostname;
  snap.ip = WiFi.localIP().toString();
  snap.state[MQ_IP] = snap.ip;
  fillFirmwareState(snap);
  if (!lastRssi || now - lastRssi >= 60000) {
    lastRssi = now | 1;
    rssi = WiFi.status() == WL_CONNECTED ? String(WiFi.RSSI()) : String("0");
    rssiSeq++;
  }
  snap.state[MQ_RSSI] = rssi;
  snap.rssiSeq = rssiSeq;
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  std::vector<std::pair<String,String>> nativeStates;
  deck::nativeMqttStates(nativeStates);
#endif
  xSemaphoreTake(s_lock, portMAX_DELAY);
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  s_nativeStates=std::move(nativeStates);s_nativeStatesAt=millis();
#endif
  s_displayWidth = displayWidth;
  s_displayHeight = displayHeight;
  s_displayRotation = displayRotation;
  bool changed = !sameDiscovery(s_snapshot, snap) || s_snapshot.rssiSeq != snap.rssiSeq;
  for (int i = 0; i < MQ_COUNT; i++) changed = changed || s_snapshot.state[i] != snap.state[i];
  if (changed) { s_snapshot = snap; s_snapshotVersion++; }
  xSemaphoreGive(s_lock);
  if (!s_task) {
    // Keep the receive buffer out of the call stack. Only this persistent
    // worker owns it after creation; release it if task creation fails.
    auto* input = static_cast<uint8_t*>(heap_caps_calloc(1, MqttInput::capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!input) {
      status("error", "Cannot allocate MQTT receive buffer");
      return;
    }
    // PSRAM stack: the worker never calls NVS, LittleFS or LVGL. Allow
    // headroom for nested MQTT callbacks, discovery and companion crypto.
    if (xTaskCreatePinnedToCoreWithCaps(task, "deck_mqtt", 12288, input, 2, &s_task, 0, MALLOC_CAP_SPIRAM) != pdPASS) {
      heap_caps_free(input);
      s_task = nullptr;
      status("error", "Cannot start MQTT worker");
    }
  }
}

// Snapshot credentials for the wallpaper worker; never expose them in portal JSON.
String mqttCompanionGeneration() {
  if (!s_lock) return String();
  xSemaphoreTake(s_lock, portMAX_DELAY);
  const String generation = time(nullptr) - s_galleryStamp < 600 ? s_galleryGeneration : String();
  xSemaphoreGive(s_lock);
  return generation;
}

bool mqttCompanionGallery(String& host, String& device, String& key) {
  if (!s_lock) return false;
  xSemaphoreTake(s_lock, portMAX_DELAY);
  const bool ready = s_companionKey.length() == 64 && s_galleryHost.length() &&
      time(nullptr) - s_galleryStamp < 600;
  if (ready) { host = s_galleryHost; device = s_deviceId; key = s_companionKey; }
  xSemaphoreGive(s_lock);
  return ready;
}
