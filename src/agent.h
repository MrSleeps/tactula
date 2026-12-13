// AI agent: a voice conversation with a xiaozhi-protocol server (WebSocket,
// Opus 16 kHz up, Opus down) or a Home Assistant Assist pipeline. Tap to start;
// the deck closes each turn on its own VAD and either ends the session
// after the reply or keeps listening for follow-up questions.
#ifndef AGENT_H
#define AGENT_H

#include <Arduino.h>
#include <ArduinoJson.h>
#include "tactula_module_sdk.h"

enum AgentState : uint8_t {
  AGENT_IDLE = 0,
  AGENT_CONNECTING,  // socket + hello
  AGENT_LISTENING,
  AGENT_THINKING,    // turn sent, no reply audio yet
  AGENT_SPEAKING,
  AGENT_ERROR,       // last session failed; shown until the next start
  AGENT_MICTEST,     // portal mic test: levels only, no server
};

bool agentHasMic();
using AgentModuleSession = void (*)(void*,const tactula_session_api*,const tactula_session_config*);
bool agentModuleSessionRegister(void* owner,AgentModuleSession run);
void agentModuleSessionUnregister(void* owner);
using AgentModuleSettings = int (*)(void*,const tactula_voice_settings_api*,uint32_t,uint32_t,tactula_voice_preferences*,char*,size_t);
bool agentModuleSettingsRegister(void* owner,AgentModuleSettings control);
void agentModuleSettingsUnregister(void* owner);
// Native Voice Assist bridge: main-loop consumer, host-owned PCM queue.
bool agentModuleWakePreference();
void agentModulePresent(bool present);
bool agentModulePresent();
// Optional MQTT voice controls, available only with a capable running provider.
enum AgentVoiceControl { VOICE_INTERNAL_SPEAKER, VOICE_MICROPHONE, VOICE_CONTINUOUS };
bool agentVoiceControlsSupported();
// PGA index 0..14, digital dB 0..24, source 0=combined, 1/2=individual ADC.
void agentMicSettings(uint8_t& pga,uint8_t& boost,uint8_t& source);
bool agentSetMicSettings(uint8_t pga,uint8_t boost,uint8_t source,String& error);
// Loop-only; copies one bounded message for the session task. No microphone needed.
bool agentQueueAnnouncement(const String& text,uint32_t ttlMs);
bool agentVoiceControlState(AgentVoiceControl control);
bool agentVoiceSetControl(AgentVoiceControl control,bool on,String& error);
bool agentModuleWakeStart();
void agentModuleWakeStop();
bool agentModuleWakePending();
int agentModuleWakeFrame(int16_t* dst,size_t capacity,uint32_t* epoch,uint32_t* dropped);
bool agentModuleWakeDetected(uint32_t epoch);
void agentModuleWakeSettings(uint32_t* values);
bool agentWakeEnabled();
bool agentWakeConfigure(bool enabled,uint8_t cutoff,uint8_t window,uint8_t step,uint32_t arena,String& err);
// The board has microphones and the feature is switched on.
bool agentAvailable();
void agentStart();
void agentStop();
// Tile tap: start when idle, otherwise end the conversation.
void agentToggle();
AgentState agentState();
// Mic level while listening, dBFS.
float agentLevel();
// Latest user and reply lines (copies).
void agentTexts(String& user, String& reply);
void agentStatusJson(JsonObject o);
void agentChimeSettingsJson(JsonObject o);
bool agentSaveChimes(const String& wake, const String& end, String& err);
bool agentSaveAudioVoiceSettings(const String& wake, const String& end, bool enabled,
                                uint8_t cutoff, uint8_t window, uint8_t step, uint32_t arena,
                                const String& mode, String& err,int speaker=-1,int microphone=-1);
// Portal: run the mics for 20 s with these gains and report levels; agentStop ends it.
void agentMicTest(uint8_t pga, uint8_t boostDb);

#endif  // AGENT_H
