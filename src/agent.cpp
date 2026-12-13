#include "agent.h"
#include "debug_log.h"
#include "agent_audio.h"
#include "audio.h"
#if defined(BOARD_IS_WAVESHARE_7B)
#include <HTTPClient.h>
#include <WebSocketsClient.h>
#include <WiFi.h>
#include <atomic>
#include <new>
#include <esp_random.h>
#include "deck_ha.h"
#include "deck_mqtt.h"
#include <Preferences.h>
#include <esp_heap_caps.h>

namespace {

// Generic capture, transport and compatibility storage for native providers.
constexpr size_t TEXT_MAX=240;
constexpr uint8_t AGENT_PGA_MAX=14,AGENT_BOOST_MAX=24;
constexpr uint8_t DEFAULT_MIC_PGA=12,DEFAULT_MIC_BOOST=6;
constexpr uint32_t DEFAULT_MIC_CONFIG=DEFAULT_MIC_PGA|(uint32_t(DEFAULT_MIC_BOOST)<<8);
std::atomic<uint32_t> s_micConfig{DEFAULT_MIC_CONFIG};
uint8_t s_sessionMicSource=0; // session task only
uint8_t micPga(uint32_t v){return v&255;}
uint8_t micBoost(uint32_t v){return (v>>8)&255;}
uint8_t micSource(uint32_t v){return (v>>16)&255;}
bool validMicConfig(uint32_t v){return micPga(v)<=AGENT_PGA_MAX&&micBoost(v)<=AGENT_BOOST_MAX&&micSource(v)<=2&&(v>>24)==0;}
std::atomic<AgentState> s_state{AGENT_IDLE};
std::atomic<bool> s_startReq{false}, s_stopReq{false}, s_testReq{false};
// Published configuration is a read-only copy of module-validated settings.
portMUX_TYPE s_settingsMux=portMUX_INITIALIZER_UNLOCKED;
tactula_voice_preferences s_preferences{};
void* s_settingsOwner=nullptr;
AgentModuleSettings s_settingsControl=nullptr;
// A separate append-only host control record keeps existing module-v2 settings
// and older provider binaries compatible. Defaults leave current behaviour intact.
constexpr uint8_t SPEAKER_ON=1,MIC_ON=2,VOICE_DEFAULT=SPEAKER_ON|MIC_ON;
std::atomic<uint8_t> s_voiceFlags{VOICE_DEFAULT};
std::atomic<bool> s_voiceControls{false},s_announcementSupported{false};
std::atomic<bool> s_announcementPending{false},s_announcementActive{false};
bool micAllowed(){return (s_voiceFlags.load()&MIC_ON)!=0;}
bool internalSpeaker(){return (s_voiceFlags.load()&SPEAKER_ON)!=0;}
tactula_voice_preferences currentPrefs(){
  portENTER_CRITICAL(&s_settingsMux);auto p=s_preferences;portEXIT_CRITICAL(&s_settingsMux);return p;
}
void publishPrefs(const tactula_voice_preferences& p){
  portENTER_CRITICAL(&s_settingsMux);s_preferences=p;portEXIT_CRITICAL(&s_settingsMux);
}
std::atomic<uint8_t> s_testPga{DEFAULT_MIC_PGA},s_testBoost{DEFAULT_MIC_BOOST};
std::atomic<bool> s_wakeCapturing{false};
std::atomic<uint32_t> s_wakeMicFrames{0};
// Transitional native wake provider: the host owns the mic and copies PCM
// into a bounded ring. The agent task never executes or retains ELF code.
// 32 x 60 ms = 1.92 seconds (60 KiB PSRAM), enough for a slow portal request.
constexpr unsigned MODULE_WAKE_FRAMES=32;
std::atomic<bool> s_moduleWake{false},s_moduleCapture{false},s_modulePresent{false};
portMUX_TYPE s_moduleMux=portMUX_INITIALIZER_UNLOCKED;
int16_t* s_moduleFrames=nullptr;
unsigned s_moduleHead=0,s_moduleCount=0;
uint32_t s_moduleEpoch=0,s_moduleDropped=0;
void moduleWakeResetQueue() {
  portENTER_CRITICAL(&s_moduleMux);
  s_moduleHead=s_moduleCount=0;++s_moduleEpoch;
  portEXIT_CRITICAL(&s_moduleMux);
}
void moduleWakePush(const int16_t* pcm) {
  portENTER_CRITICAL(&s_moduleMux);
  if(s_moduleWake && s_moduleFrames && s_moduleCapture) {
    if(s_moduleCount==MODULE_WAKE_FRAMES) {
      // Drop only the oldest frame. Keep the newest contiguous audio, and
      // signal the discontinuity so inference resets once it next consumes.
      ++s_moduleDropped;s_moduleHead=(s_moduleHead+1)%MODULE_WAKE_FRAMES;--s_moduleCount;++s_moduleEpoch;
    }
    unsigned tail=(s_moduleHead+s_moduleCount)%MODULE_WAKE_FRAMES;
    memcpy(s_moduleFrames+tail*AGENT_FRAME,pcm,AGENT_FRAME*sizeof(int16_t));
    ++s_moduleCount;
  }
  portEXIT_CRITICAL(&s_moduleMux);
}
TaskHandle_t s_task = nullptr;
portMUX_TYPE s_sessionMux=portMUX_INITIALIZER_UNLOCKED;
void* s_sessionOwner=nullptr;
AgentModuleSession s_sessionRun=nullptr;
std::atomic<bool> s_sessionInFlight{false};
char s_announcement[1025]{};
uint32_t s_announcementDeadline=0;
// The session mutex protects the pending buffer. The task owns its copy.
bool takeAnnouncement(char* out){
  portENTER_CRITICAL(&s_sessionMux);
  bool ready=s_announcementPending&&s_announcementSupported&&s_modulePresent&&int32_t(s_announcementDeadline-millis())>0;
  if(ready)memcpy(out,s_announcement,sizeof(s_announcement));
  s_announcementPending=false;s_announcement[0]=0;
  portEXIT_CRITICAL(&s_sessionMux);return ready;
}

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
portMUX_TYPE s_chimeMux = portMUX_INITIALIZER_UNLOCKED;
char s_lastWakeChime[100] = "not played", s_lastEndChime[100] = "not played";
char s_user[TEXT_MAX] = "", s_reply[TEXT_MAX] = "", s_error[80] = "";
std::atomic<uint32_t> s_upFrames{0},s_downFrames{0},s_turns{0};

// Session event log for /api/agent: what happened when, relative to the tap.
constexpr int EV_MAX = 48;
struct Ev { uint32_t ms; char msg[44]; };
Ev s_ev[EV_MAX];
int s_evN = 0;
uint32_t s_evT0 = 0;

void ev(const char* fmt, ...) {
  char m[44];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(m, sizeof(m), fmt, ap);
  va_end(ap);
  portENTER_CRITICAL(&s_mux);
  Ev& e = s_ev[s_evN++ % EV_MAX];
  e.ms = millis() - s_evT0;
  memcpy(e.msg, m, sizeof(m));
  portEXIT_CRITICAL(&s_mux);
}

const char* const STATE_NAMES[] = {"idle", "connecting", "listening", "thinking", "speaking", "error", "mic test"};

void readChimes(String& wake,String& end){auto p=currentPrefs();wake=p.wake_sound;end=p.end_sound;}
void recordChime(bool rising, const String& choice, const char* result, size_t samples = 0) {
  char detail[100];
  snprintf(detail, sizeof(detail), "%s: %s (%u samples)", choice.c_str(), result, (unsigned)samples);
  portENTER_CRITICAL(&s_chimeMux);
  strlcpy(rising ? s_lastWakeChime : s_lastEndChime, detail, sizeof(s_lastWakeChime));
  portEXIT_CRITICAL(&s_chimeMux);
  debugSerial.printf("Agent %s sound: %s\n", rising ? "wake" : "end", detail);
  ev("%s %.34s", rising ? "wake" : "end", detail);
}
// Persistent blob and migration adapters. Defaults and validation live in ELF.
int loadProviderSettings(tactula_voice_preferences* p){
  if(!p||p->size!=sizeof(*p))return -1;
  Preferences prefs;bool legacy=false;
  if(prefs.begin("voice-wake",true)){
    size_t size=prefs.getBytesLength("module-v2");
    if(size){
      bool ok=size==sizeof(*p)&&prefs.getBytes("module-v2",p,sizeof(*p))==sizeof(*p);prefs.end();return ok?1:-1;
    }
    struct Legacy {uint32_t version,enabled,cutoff,window,step,arena;};Legacy old{};
    if(prefs.getBytesLength("settings")==sizeof(old)&&prefs.getBytes("settings",&old,sizeof(old))==sizeof(old)&&old.version==1){
      p->enabled=old.enabled;p->cutoff=old.cutoff;p->window=old.window;p->step=old.step;p->arena=old.arena;legacy=true;
    }
    if(prefs.isKey("continuous")){p->continuous=prefs.getBool("continuous",false);legacy=true;}prefs.end();
  }
  if(prefs.begin("voice-chime",true)){
    String sounds=prefs.getString("sounds","");prefs.end();int sep=sounds.indexOf('\n');
    if(sep>=0){strlcpy(p->wake_sound,sounds.substring(0,sep).c_str(),sizeof(p->wake_sound));strlcpy(p->end_sound,sounds.substring(sep+1).c_str(),sizeof(p->end_sound));legacy=true;}
  }
  return legacy?2:0;
}
int storeProviderSettings(const tactula_voice_preferences* p){
  if(!p||p->size!=sizeof(*p))return -1;
  Preferences prefs;if(!prefs.begin("voice-wake",false))return -1;
  prefs.putBytes("module-v2",p,sizeof(*p));tactula_voice_preferences check{};
  bool ok=prefs.getBytes("module-v2",&check,sizeof(check))==sizeof(check)&&!memcmp(&check,p,sizeof(check));prefs.end();return ok?0:-1;
}
int validateProviderSound(const char* name,char* error,size_t capacity){
  if(!name||!error||!capacity)return -1;
  String choice=name,err;bool ok=false;
  if(audioVoiceCompanionName(choice)){ok=audioVoiceCached(choice);if(!ok)err="Companion cue not cached";}
  else{uint32_t rate=0,ms=0;uint8_t channels=0;ok=audioProbe(choice,rate,channels,ms,err);if(ok&&ms>2000){ok=false;err="Choose a WAV no longer than 2 seconds";}}
  if(!ok)strlcpy(error,err.c_str(),capacity);return ok?0:-1;
}
const tactula_voice_settings_api settingsApi={sizeof(tactula_voice_settings_api),loadProviderSettings,storeProviderSettings,validateProviderSound};
bool updateProviderSettings(tactula_voice_preferences p,String& error){
  if(!s_settingsOwner||!s_settingsControl){error="Start Voice Assist first";return false;}
  char why[160]{};
  if(s_settingsControl(s_settingsOwner,&settingsApi,1,agentWakeEnabled(),&p,why,sizeof(why))!=0){error=why[0]?why:"Voice settings rejected";return false;}
  publishPrefs(p);return true;
}
// Persist flags on the loop task, then enforce them at the capture boundary.
uint8_t loadVoiceFlags(){
  Preferences prefs;uint8_t flags=VOICE_DEFAULT;
  if(prefs.begin("voice-wake",true)){flags=prefs.getUChar("controls-v1",VOICE_DEFAULT);prefs.end();}
  return flags<=VOICE_DEFAULT?flags:VOICE_DEFAULT;
}
bool saveVoiceFlags(uint8_t flags,String& error){
  const uint8_t old=s_voiceFlags.load();if(old==flags)return true;
  Preferences prefs;if(!prefs.begin("voice-wake",false)){error="Voice controls could not be saved";return false;}
  const bool ok=prefs.putUChar("controls-v1",flags)==1; prefs.end();
  if(!ok){error="Voice controls could not be saved";return false;}
  s_voiceFlags.store(flags);
  if(!(flags&MIC_ON)){
    s_startReq=false;s_testReq=false;
    if(!s_announcementActive){s_stopReq=true;agentAudioCapture(false);agentAudioStop();agentStop();}
    moduleWakeResetQueue();
  }else if((old&SPEAKER_ON)&&!(flags&SPEAKER_ON)&&s_sessionInFlight.load()){
    // Do not leave an already active continuous session running in external mode.
    agentStop();
  }
  return true;
}
// Host transport: no Assist pipeline, VAD, TTS policy or session state machine.
struct SessionTransport {
  WebSocketsClient ws;
  HTTPClient http;
  String host,token,base;
  uint16_t port=0;
  tactula_session_ws_event event=nullptr;
  bool opened=false;
};
SessionTransport* transport=nullptr; // exclusively on the capture/session task
int sessionCancelled(){return !s_modulePresent.load()||(!s_announcementActive&&!micAllowed())?2:s_stopReq.load()?1:0;}
void sessionDelay(uint32_t ms){vTaskDelay(max<TickType_t>(1,pdMS_TO_TICKS(ms)));}
void sessionReport(uint32_t state,const char* user,const char* reply,const char* error,uint32_t turns,uint32_t up,uint32_t down){
  if(state>AGENT_MICTEST)return;
  if(s_state.load()!=state)ev("%s",STATE_NAMES[state]);
  portENTER_CRITICAL(&s_mux);
  if(user)strlcpy(s_user,user,sizeof(s_user));
  if(reply)strlcpy(s_reply,reply,sizeof(s_reply));
  if(error)strlcpy(s_error,error,sizeof(s_error));
  portEXIT_CRITICAL(&s_mux);
  s_turns=turns;s_upFrames=up;s_downFrames=down;s_state=static_cast<AgentState>(state);
}
void sessionEvent(const char* msg){if(msg)ev("%.43s",msg);}
int sessionAudioStart(uint32_t pga,uint32_t boost){const bool announce=s_announcementActive.load();return (announce||micAllowed())&&agentAudioStart(min<uint32_t>(pga,AGENT_PGA_MAX),min<uint32_t>(boost,AGENT_BOOST_MAX),false,announce,s_sessionMicSource)?1:0;}
int sessionAudioRunning(){return agentAudioRunning()?1:0;}
void sessionCapture(uint32_t on){agentAudioCapture(on!=0&&micAllowed()&&!s_announcementActive);}
int sessionPop(int16_t* pcm,float* db){return !s_announcementActive&&micAllowed()&&pcm&&db&&agentAudioPopFrame(pcm,*db)?1:0;}
int sessionFloorReady(){return agentAudioFloorReady()?1:0;}
int16_t* sessionLoadCue(const char* name,size_t* count){
  if(!name||!count)return nullptr;
  *count=0;
  String err;return audioLoadVoicePcm(name,*count,err);
}
void sessionCueStatus(uint32_t rising,const char* choice,const char* result,size_t n){recordChime(rising!=0,choice?choice:"",result?result:"",n);}
int sessionWsOpen(){
  if(!transport||sessionCancelled()||WiFi.status()!=WL_CONNECTED)return 0;
  String err;
  if(!deck::haEndpoint(transport->host,transport->port,transport->token,err))return 0;
  transport->base="http://"+transport->host+":"+String(transport->port);
  transport->ws.setExtraHeaders("");
  transport->ws.setReconnectInterval(1000);
  transport->ws.onEvent([](WStype_t kind,uint8_t* p,size_t len){
    auto* t=transport;if(!t||!t->event)return;
    if(kind==WStype_TEXT){
      JsonDocument doc;
      if(!deserializeJson(doc,p,len)&&doc["type"]=="auth_required"){
        JsonDocument auth;auth["type"]="auth";auth["access_token"]=t->token;
        String out;serializeJson(auth,out);t->ws.sendTXT(out);return;
      }
      t->event(3,reinterpret_cast<const char*>(p),len);
    }else if(kind==WStype_CONNECTED)t->event(1,nullptr,0);
    else if(kind==WStype_DISCONNECTED)t->event(2,nullptr,0);
    else if(kind==WStype_ERROR)t->event(4,reinterpret_cast<const char*>(p),len);
  });
  transport->opened=true;
  transport->ws.begin(transport->host.c_str(),transport->port,"/api/websocket","");
  return 1;
}
void sessionWsPoll(tactula_session_ws_event event){
  if(!transport||!transport->opened)return;
  transport->event=event;transport->ws.loop();transport->event=nullptr;
}
int sessionWsSend(uint32_t binary,const void* p,size_t n){
  if(!transport||!transport->opened||!p||!n||n>16384||sessionCancelled())return 0;
  auto* bytes=const_cast<uint8_t*>(static_cast<const uint8_t*>(p));
  return binary?transport->ws.sendBIN(bytes,n):transport->ws.sendTXT(bytes,n);
}
void sessionWsClose(){if(transport&&transport->opened){transport->event=nullptr;transport->opened=false;transport->ws.disconnect();}}
bool validSessionPath(const char* path){return path&&strlen(path)<512&&!strncmp(path,"/api/",5)&&!strchr(path,'\r')&&!strchr(path,'\n')&&!strstr(path,"..");}
int sessionHttpPost(const char* path,const char* body,char* out,size_t cap){
  if(!transport||sessionCancelled()||!validSessionPath(path)||!body||strlen(body)>8192||!out||cap<2||cap>16384)return -1;
  HTTPClient http;http.setConnectTimeout(1500);http.setTimeout(8000);
  if(!http.begin(transport->base+path))return -1;
  http.addHeader("Authorization","Bearer "+transport->token);http.addHeader("Content-Type","application/json");
  int code=http.POST(String(body));
  if(code==200){String response=http.getString();if(response.length()>=cap)code=-1;else strlcpy(out,response.c_str(),cap);}
  http.end();return code;
}
int sessionHttpGet(const char* path){
  if(!transport||sessionCancelled()||!validSessionPath(path))return -1;
  auto& http=transport->http;http.end();http.useHTTP10(true);http.setConnectTimeout(1500);http.setTimeout(8000);
  if(!http.begin(transport->base+path))return -1;
  const int code=http.GET();if(code!=200)http.end();return code;
}
int sessionHttpRead(void* bytes,size_t cap){
  if(!transport||!bytes||!cap||cap>16384||sessionCancelled())return -1;
  auto* in=transport->http.getStreamPtr();if(!in)return -1;
  const int n=in->available();
  if(n<=0)return transport->http.connected()?0:-1;
  return in->read(static_cast<uint8_t*>(bytes),min<size_t>(cap,n));
}
void sessionHttpClose(){if(transport)transport->http.end();}
int sessionPublishReply(const char* text,size_t length){
  return !sessionCancelled()&&mqttQueueVoiceReply(text,length)?1:0;
}
const tactula_session_api sessionApi={
  sizeof(tactula_session_api),sessionCancelled,sessionDelay,sessionReport,sessionEvent,
  sessionAudioStart,agentAudioStop,sessionAudioRunning,sessionCapture,sessionPop,
  agentAudioFloor,sessionFloorReady,agentAudioQueued,agentAudioRoom,agentAudioPush,
  agentAudioFlush,agentAudioLastPlayMs,sessionLoadCue,sessionCueStatus,
  sessionWsOpen,sessionWsPoll,sessionWsSend,sessionWsClose,sessionHttpPost,sessionHttpGet,sessionHttpRead,sessionHttpClose,sessionPublishReply
};
void runModuleSession(bool test,const char* announcement=nullptr){
  if(announcement?!s_announcementSupported.load():!micAllowed())return;
  AgentModuleSession run=nullptr;void* owner=nullptr;
  portENTER_CRITICAL(&s_sessionMux);
  if(s_modulePresent&&s_sessionRun&&!s_sessionInFlight){run=s_sessionRun;owner=s_sessionOwner;s_announcementActive=announcement!=nullptr;s_sessionInFlight=true;}
  portEXIT_CRITICAL(&s_sessionMux);
  if(!run)return;
  tactula_session_config cfg{};
  const auto p=currentPrefs();
  cfg.size=sizeof(cfg);cfg.continuous=p.continuous&&internalSpeaker();cfg.mic_test=test;
  cfg.external_reply=s_voiceControls.load()&&!internalSpeaker();
  if(announcement)strlcpy(cfg.announcement_text,announcement,sizeof(cfg.announcement_text));
  strlcpy(cfg.mqtt_identifier,mqttDeviceIdentifier(),sizeof(cfg.mqtt_identifier));
  const uint32_t mic=s_micConfig.load();s_sessionMicSource=micSource(mic);
  cfg.pga=test?s_testPga.load():micPga(mic);cfg.boost_db=test?s_testBoost.load():micBoost(mic);
  // Session timing, preferred pipeline and cue policy are selected by the module.
  strlcpy(cfg.wake_sound,p.wake_sound,sizeof(cfg.wake_sound));strlcpy(cfg.end_sound,p.end_sound,sizeof(cfg.end_sound));
  portENTER_CRITICAL(&s_mux);s_evN=0;s_evT0=millis();portEXIT_CRITICAL(&s_mux);
  sessionReport(test?AGENT_MICTEST:AGENT_CONNECTING,"","","",0,0,0);
  auto* t=new(std::nothrow) SessionTransport;
  if(t){transport=t;run(owner,&sessionApi,&cfg);sessionHttpClose();sessionWsClose();transport=nullptr;delete t;}
  else sessionReport(AGENT_ERROR,nullptr,nullptr,"No session transport memory",0,0,0);
  agentAudioCapture(false);agentAudioStop();
  if(s_state!=AGENT_ERROR)s_state=AGENT_IDLE;
  // The callback and all host transport callbacks have returned. No module
  // pointers are accessed after this release, including during unload.
  s_announcementActive=false;
  s_sessionInFlight.store(false,std::memory_order_release);
}
void agentTask(void*) {
  uint32_t wakeMic=DEFAULT_MIC_CONFIG;
  for (;;) {
      if(s_wakeCapturing){
        if(!micAllowed()||!s_moduleWake.load()||wakeMic!=s_micConfig.load()||s_startReq||s_testReq||s_announcementPending||s_stopReq.exchange(false)){
          agentAudioCapture(false);agentAudioStop();s_wakeCapturing=false;s_moduleCapture=false;moduleWakeResetQueue();
        }else if(!agentAudioRunning()){
          s_wakeCapturing=false;s_moduleCapture=false;moduleWakeResetQueue();
          if(!audioWakeInterrupted())vTaskDelay(pdMS_TO_TICKS(200));
        }else{
          static int16_t frame[AGENT_FRAME];float db;
          while(micAllowed()&&agentAudioPopFrame(frame,db)){
            ++s_wakeMicFrames;
            moduleWakePush(frame);
          }
          vTaskDelay(pdMS_TO_TICKS(10));continue;
        }
      }
      if(agentAudioRunning()||audioExclusiveBusy()){
        vTaskDelay(pdMS_TO_TICKS(20));continue;
      }

      s_stopReq=false;
      if(s_announcementPending){char text[sizeof(s_announcement)]{};if(takeAnnouncement(text)){runModuleSession(false,text);continue;}}
      if(s_testReq.exchange(false)){runModuleSession(true);continue;}
      if(s_startReq.exchange(false)){runModuleSession(false);continue;}
      if(micAllowed()&&s_moduleWake&&s_modulePresent){
        wakeMic=s_micConfig.load();
        if(agentAudioStart(micPga(wakeMic),micBoost(wakeMic),true,false,micSource(wakeMic))){
          moduleWakeResetQueue();s_moduleCapture=true;s_wakeCapturing=true;agentAudioCapture(micAllowed());
          if(!micAllowed())agentAudioStop();
        }
        vTaskDelay(pdMS_TO_TICKS(100));continue;
      }
      ulTaskNotifyTake(pdTRUE,portMAX_DELAY);
  }
}

void kick() {
  if (!s_task) xTaskCreatePinnedToCore(agentTask, "agent", 16384, nullptr, 3, &s_task, 1);
  if (s_task) xTaskNotifyGive(s_task);
}

}  // namespace

bool agentHasMic() { return true; }
bool agentModuleSessionRegister(void* owner,AgentModuleSession run){
  if(!owner||!run)return false;
  portENTER_CRITICAL(&s_sessionMux);
  bool ok=!s_sessionRun&&!s_sessionInFlight;
  if(ok){s_sessionOwner=owner;s_sessionRun=run;}
  portEXIT_CRITICAL(&s_sessionMux);return ok;
}
void agentModuleSessionUnregister(void* owner){
  portENTER_CRITICAL(&s_sessionMux);
  bool owns=s_sessionOwner==owner;
  if(owns){s_sessionOwner=nullptr;s_sessionRun=nullptr;s_modulePresent=false;s_startReq=false;s_testReq=false;s_stopReq=true;s_announcementPending=false;s_announcement[0]=0;}
  portEXIT_CRITICAL(&s_sessionMux);
  if(!owns)return;
  const uint32_t started=millis();
  while(s_sessionInFlight.load(std::memory_order_acquire)){
    if(millis()-started>20000){debugSerial.println("Native session did not return; aborting before ELF unload");abort();}
    vTaskDelay(1);
  }
}
bool agentModuleSettingsRegister(void* owner,AgentModuleSettings control){
  if(!owner||!control||s_settingsOwner)return false;
  tactula_voice_preferences p{};char why[160]{};
  if(control(owner,&settingsApi,0,0,&p,why,sizeof(why))!=0){debugSerial.printf("Native voice settings: %s\n",why);return false;}
  publishPrefs(p);s_settingsOwner=owner;s_settingsControl=control;
  // Older providers reject op 2. Leave their behaviour and discovery unchanged.
  auto probe=p;char capabilityError[160]{};
  const bool supported=control(owner,&settingsApi,2,0,&probe,capabilityError,sizeof(capabilityError))==0;
  s_voiceFlags.store(supported?loadVoiceFlags():VOICE_DEFAULT);
  Preferences micPrefs;uint32_t mic=DEFAULT_MIC_CONFIG;
  if(micPrefs.begin("voice-wake",true)){mic=micPrefs.getUInt("mic-input-v1",DEFAULT_MIC_CONFIG);micPrefs.end();}
  s_micConfig.store(validMicConfig(mic)?mic:DEFAULT_MIC_CONFIG);
  s_voiceControls.store(supported);
  probe=p;capabilityError[0]=0;
  s_announcementSupported.store(supported&&control(owner,&settingsApi,3,0,&probe,capabilityError,sizeof(capabilityError))==0);
  if(supported&&!internalSpeaker()&&p.continuous){
    p.continuous=0;String error;
    if(!updateProviderSettings(p,error)){s_voiceControls=false;s_announcementSupported=false;s_voiceFlags=VOICE_DEFAULT;s_settingsOwner=nullptr;s_settingsControl=nullptr;return false;}
  }
  return true;
}
void agentModuleSettingsUnregister(void* owner){if(s_settingsOwner==owner){s_voiceControls=false;s_announcementSupported=false;s_settingsOwner=nullptr;s_settingsControl=nullptr;}}
void agentChimeSettingsJson(JsonObject o) {
  String wake, end; readChimes(wake, end);
  o["wake"] = wake; o["end"] = end;
  char lastWake[sizeof(s_lastWakeChime)], lastEnd[sizeof(s_lastEndChime)];
  portENTER_CRITICAL(&s_chimeMux);
  memcpy(lastWake, s_lastWakeChime, sizeof(lastWake));
  memcpy(lastEnd, s_lastEndChime, sizeof(lastEnd));
  portEXIT_CRITICAL(&s_chimeMux);
  o["last_wake"] = lastWake; o["last_end"] = lastEnd;
}
// Legacy HTTP inputs are translated into one provider-owned transaction.
bool agentSaveChimes(const String& wake,const String& end,String& err){
  auto p=currentPrefs();
  if(wake.length()>=sizeof(p.wake_sound)||end.length()>=sizeof(p.end_sound)){err="Sound name too long";return false;}
  strlcpy(p.wake_sound,wake.c_str(),sizeof(p.wake_sound));strlcpy(p.end_sound,end.c_str(),sizeof(p.end_sound));return updateProviderSettings(p,err);
}
bool agentWakeEnabled(){return s_moduleWake.load()||s_moduleCapture.load();}
bool agentModuleWakePreference(){return micAllowed()&&currentPrefs().enabled!=0;}
bool agentVoiceControlsSupported(){return s_modulePresent.load()&&s_voiceControls.load();}
bool agentQueueAnnouncement(const String& text,uint32_t ttlMs){
  if(!s_announcementSupported||!s_modulePresent||!text.length()||text.length()>1024||!ttlMs||ttlMs>60000)return false;
  portENTER_CRITICAL(&s_sessionMux);
  const bool ok=s_sessionRun&&(!s_announcementPending||int32_t(s_announcementDeadline-millis())<=0);
  if(ok){strlcpy(s_announcement,text.c_str(),sizeof(s_announcement));s_announcementDeadline=millis()+ttlMs;s_announcementPending=true;}
  portEXIT_CRITICAL(&s_sessionMux);
  if(ok)kick();return ok;
}
void agentMicSettings(uint8_t& pga,uint8_t& boost,uint8_t& source){const auto v=s_micConfig.load();pga=micPga(v);boost=micBoost(v);source=micSource(v);}
bool agentSetMicSettings(uint8_t pga,uint8_t boost,uint8_t source,String& error){
  if(!agentVoiceControlsSupported()){error="Voice controls unavailable";return false;}
  const uint32_t next=uint32_t(pga)|(uint32_t(boost)<<8)|(uint32_t(source)<<16);
  if(!validMicConfig(next)){error="Invalid microphone settings";return false;}
  if(next==s_micConfig.load())return true;
  Preferences prefs;if(!prefs.begin("voice-wake",false)){error="Microphone settings could not be saved";return false;}
  const bool ok=prefs.putUInt("mic-input-v1",next)==sizeof(next);prefs.end();
  if(!ok){error="Microphone settings could not be saved";return false;}
  s_micConfig.store(next);kick();return true;
}
bool agentVoiceControlState(AgentVoiceControl control){
  if(control==VOICE_INTERNAL_SPEAKER)return internalSpeaker();
  if(control==VOICE_MICROPHONE)return micAllowed();
  return internalSpeaker()&&currentPrefs().continuous!=0;
}
bool agentVoiceSetControl(AgentVoiceControl control,bool on,String& error){
  if(!agentVoiceControlsSupported()){error="Voice controls unavailable";return false;}
  auto p=currentPrefs();const auto old=p;
  uint8_t flags=s_voiceFlags.load();
  if(control==VOICE_CONTINUOUS){
    if(on&&!internalSpeaker()){error="Continuous requires the internal speaker";return false;}
    p.continuous=on;return updateProviderSettings(p,error);
  }
  const uint8_t bit=control==VOICE_MICROPHONE?MIC_ON:SPEAKER_ON;
  flags=on?flags|bit:flags&~bit;
  if(!(flags&SPEAKER_ON)&&p.continuous){p.continuous=0;if(!updateProviderSettings(p,error))return false;}
  if(!saveVoiceFlags(flags,error)){
    if(p.continuous!=old.continuous){String ignored;updateProviderSettings(old,ignored);}return false;
  }
  return true;
}
bool agentModulePresent(){return s_modulePresent.load();}
void agentModulePresent(bool present){s_modulePresent=present;if(!present){portENTER_CRITICAL(&s_sessionMux);s_announcementPending=false;s_announcement[0]=0;portEXIT_CRITICAL(&s_sessionMux);agentModuleWakeStop();if(s_task){s_startReq=false;s_testReq=false;agentStop();}}}
bool agentWakeConfigure(bool enabled,uint8_t cutoff,uint8_t window,uint8_t step,uint32_t arena,String& err){
  if(enabled&&!micAllowed()){err="Enable the microphone first";return false;}
  auto p=currentPrefs();p.enabled=enabled;
  if(enabled||cutoff||window||step||arena){p.cutoff=cutoff;p.window=window;p.step=step;p.arena=arena;}return updateProviderSettings(p,err);
}
bool agentSaveAudioVoiceSettings(const String& wake,const String& end,bool enabled,uint8_t cutoff,uint8_t window,uint8_t step,uint32_t arena,const String& mode,String& err,int speaker,int microphone){
  auto p=currentPrefs();const auto old=p;
  if((speaker>=0||microphone>=0)&&!agentVoiceControlsSupported()){err="Voice controls unavailable";return false;}
  uint8_t flags=s_voiceFlags.load();
  if(speaker>=0)flags=speaker?flags|SPEAKER_ON:flags&~SPEAKER_ON;
  if(microphone>=0)flags=microphone?flags|MIC_ON:flags&~MIC_ON;
  if(wake.length()>=sizeof(p.wake_sound)||end.length()>=sizeof(p.end_sound)){err="Sound name too long";return false;}
  if(mode.length()&&mode!="one-shot"&&mode!="continuous"){err="Invalid conversation mode";return false;}
  if(mode.length())p.continuous=mode=="continuous";
  if(!(flags&SPEAKER_ON))p.continuous=0;
  p.enabled=enabled;p.cutoff=cutoff;p.window=window;p.step=step;p.arena=arena;
  strlcpy(p.wake_sound,wake.c_str(),sizeof(p.wake_sound));strlcpy(p.end_sound,end.c_str(),sizeof(p.end_sound));
  if(!updateProviderSettings(p,err))return false;
  if(!saveVoiceFlags(flags,err)){String ignored;updateProviderSettings(old,ignored);return false;}
  return true;
}
// Called only by the native loader on the main loop, never by ELF workers.
bool agentModuleWakeStart(){
  if(s_moduleWake)return true;
  if(!micAllowed()||s_wakeCapturing||s_moduleCapture||!agentAvailable()||
     (s_state!=AGENT_IDLE&&s_state!=AGENT_ERROR)||s_startReq||s_testReq)return false;
  auto* frames=(int16_t*)heap_caps_malloc(MODULE_WAKE_FRAMES*AGENT_FRAME*sizeof(int16_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  if(!frames)return false;
  portENTER_CRITICAL(&s_moduleMux);
  s_moduleFrames=frames;s_moduleHead=s_moduleCount=s_moduleDropped=0;++s_moduleEpoch;s_moduleWake=true;
  portEXIT_CRITICAL(&s_moduleMux);
  kick();
  if(!s_task){agentModuleWakeStop();return false;}
  return true;
}
void agentModuleWakeStop(){
  portENTER_CRITICAL(&s_moduleMux);
  s_moduleWake=false;auto* frames=s_moduleFrames;s_moduleFrames=nullptr;
  s_moduleHead=s_moduleCount=0;++s_moduleEpoch;
  portEXIT_CRITICAL(&s_moduleMux);
  heap_caps_free(frames);
  if(s_task)kick();
}
bool agentModuleWakePending(){
  portENTER_CRITICAL(&s_moduleMux);
  bool pending=s_moduleWake&&s_moduleCapture&&s_moduleCount;
  portEXIT_CRITICAL(&s_moduleMux);return pending;
}
int agentModuleWakeFrame(int16_t* dst,size_t capacity,uint32_t* epoch,uint32_t* dropped){
  if(!dst||capacity<AGENT_FRAME||!epoch||!dropped)return -1;
  portENTER_CRITICAL(&s_moduleMux);
  *epoch=s_moduleEpoch;*dropped=s_moduleDropped;
  int result=0;
  if(!s_moduleWake||!s_moduleFrames)result=-1;
  else if(s_moduleCapture&&s_moduleCount){
    memcpy(dst,s_moduleFrames+s_moduleHead*AGENT_FRAME,AGENT_FRAME*sizeof(int16_t));
    s_moduleHead=(s_moduleHead+1)%MODULE_WAKE_FRAMES;--s_moduleCount;result=AGENT_FRAME;
  }
  portEXIT_CRITICAL(&s_moduleMux);return result;
}
bool agentModuleWakeDetected(uint32_t epoch){
  portENTER_CRITICAL(&s_moduleMux);
  bool ok=micAllowed()&&s_moduleWake&&s_moduleCapture&&epoch==s_moduleEpoch&&!s_startReq&&!s_testReq&&!s_stopReq&&!s_announcementPending&&!s_announcementActive&&
    (s_state==AGENT_IDLE||s_state==AGENT_ERROR);
  if(ok){s_startReq=true;s_moduleHead=s_moduleCount=0;++s_moduleEpoch;}
  portEXIT_CRITICAL(&s_moduleMux);
  if(ok){debugSerial.println("Agent wake: module detected word");kick();}
  return ok;
}
void agentModuleWakeSettings(uint32_t* values){
  if(!values)return;
  const auto p=currentPrefs();values[0]=p.cutoff;values[1]=p.window;values[2]=p.step;values[3]=p.arena;
}
bool agentAvailable() { return agentModulePresent(); }

void agentStart() {
  if (!agentAvailable()||!micAllowed()) return;
  s_startReq = true;
  kick();
}

void agentStop() {
  s_stopReq = true;
  kick();
}

void agentToggle() {
  const AgentState st = s_state;
  if (st == AGENT_IDLE || st == AGENT_ERROR) agentStart();
  else agentStop();
}

AgentState agentState() { return s_state; }
float agentLevel() { return agentAudioMicLevel(); }

void agentTexts(String& user, String& reply) {
  char u[TEXT_MAX], r[TEXT_MAX];
  portENTER_CRITICAL(&s_mux);
  memcpy(u, s_user, TEXT_MAX);
  memcpy(r, s_reply, TEXT_MAX);
  portEXIT_CRITICAL(&s_mux);
  user = u;
  reply = r;
}

void agentStatusJson(JsonObject o) {
  o["mic"] = true;
  o["enabled"] = agentAvailable();
  o["voice_module"]=agentModulePresent();
  const auto p=currentPrefs();
  o["conversation_mode"] = internalSpeaker()&&p.continuous ? "continuous" : "one-shot";
  o["voice_controls"]=agentVoiceControlsSupported();
  const auto mic=s_micConfig.load();JsonObject input=o["mic_input"].to<JsonObject>();
  input["pga"]=micPga(mic);input["boost_db"]=micBoost(mic);input["source"]=micSource(mic);
  o["announcement_supported"]=s_announcementSupported.load();o["announcement_pending"]=s_announcementPending.load();
  o["internal_speaker"]=internalSpeaker();o["microphone_enabled"]=micAllowed();
  agentChimeSettingsJson(o["chimes"].to<JsonObject>());
  JsonObject w=o["wake"].to<JsonObject>();w["ready"]=s_moduleWake.load();w["enabled"]=s_moduleWake.load();w["saved_enabled"]=p.enabled!=0;w["busy"]=agentWakeEnabled();w["listening"]=s_moduleCapture.load()&&agentAudioRunning();w["mic_frames"]=s_wakeMicFrames.load();
  w["cutoff"]=p.cutoff;w["window"]=p.window;w["step"]=p.step;w["arena"]=p.arena;
  o["state"] = STATE_NAMES[s_state.load()];
  o["level"] = agentAudioMicLevel();
  o["floor"] = agentAudioFloor();
  JsonObject micDiag=o["mic_diagnostics"].to<JsonObject>();
  float mic1=0,mic2=0;uint32_t clips=0,samples=0;
  const bool valid=micAllowed()&&agentAudioMicDiagnostics(mic1,mic2,clips,samples);
  micDiag["valid"]=valid;
  if(valid){micDiag["mic1_dbfs"]=mic1;micDiag["mic2_dbfs"]=mic2;micDiag["input_clips"]=clips;micDiag["samples"]=samples;micDiag["window_ms"]=3000;}
  o["turns"] = s_turns.load(std::memory_order_relaxed);
  o["up_frames"] = s_upFrames.load(std::memory_order_relaxed);
  o["down_frames"] = s_downFrames.load(std::memory_order_relaxed);
  o["queued"] = agentAudioQueued();
  String u, r;
  agentTexts(u, r);
  o["user"] = u;
  o["reply"] = r;
  char e[sizeof(s_error)];
  portENTER_CRITICAL(&s_mux);
  memcpy(e, s_error, sizeof(e));
  portEXIT_CRITICAL(&s_mux);
  o["error"] = e;
  o["task_stack_free"] = s_task ? uxTaskGetStackHighWaterMark(s_task) : 0;
  o["record_frames"] = agentAudioRecFrames();
  JsonArray evs = o["events"].to<JsonArray>();
  portENTER_CRITICAL(&s_mux);
  const int n = min(s_evN, EV_MAX);
  Ev copy[EV_MAX];
  for (int i = 0; i < n; i++) copy[i] = s_ev[(s_evN - n + i) % EV_MAX];
  portEXIT_CRITICAL(&s_mux);
  for (int i = 0; i < n; i++) evs.add(String(copy[i].ms) + " " + copy[i].msg);
}

void agentMicTest(uint8_t pga, uint8_t boostDb) {
  if(!agentAvailable()||!micAllowed())return;
  s_testPga = min<uint8_t>(pga, AGENT_PGA_MAX);
  s_testBoost = min<uint8_t>(boostDb, AGENT_BOOST_MAX);
  s_testReq = true;
  kick();
}

#else

bool agentHasMic() { return false; }
bool agentModuleSessionRegister(void*,AgentModuleSession){return false;}
void agentModuleSessionUnregister(void*){}
bool agentModuleSettingsRegister(void*,AgentModuleSettings){return false;}
void agentModuleSettingsUnregister(void*){}
void agentChimeSettingsJson(JsonObject) {}
bool agentSaveChimes(const String&, const String&, String& err) {err="Unsupported board";return false;}
bool agentWakeEnabled(){return false;}
bool agentWakeConfigure(bool,uint8_t,uint8_t,uint8_t,uint32_t,String& err){err="Unsupported board";return false;}
bool agentSaveAudioVoiceSettings(const String&, const String&, bool, uint8_t, uint8_t, uint8_t, uint32_t, const String&, String& err,int,int) {err="Unsupported board";return false;}
bool agentVoiceControlsSupported(){return false;}
bool agentQueueAnnouncement(const String&,uint32_t){return false;}
void agentMicSettings(uint8_t& pga,uint8_t& boost,uint8_t& source){pga=12;boost=6;source=0;}
bool agentSetMicSettings(uint8_t,uint8_t,uint8_t,String& err){err="Unsupported board";return false;}
bool agentVoiceControlState(AgentVoiceControl){return false;}
bool agentVoiceSetControl(AgentVoiceControl,bool,String& err){err="Unsupported board";return false;}
bool agentModuleWakePreference(){return false;}
bool agentModulePresent(){return false;}
void agentModulePresent(bool){}
bool agentModuleWakeStart(){return false;}
void agentModuleWakeStop(){}
bool agentModuleWakePending(){return false;}
int agentModuleWakeFrame(int16_t*,size_t,uint32_t*,uint32_t*){return -1;}
bool agentModuleWakeDetected(uint32_t){return false;}
void agentModuleWakeSettings(uint32_t*){}
bool agentAvailable() { return false; }
void agentStart() {}
void agentStop() {}
void agentToggle() {}
AgentState agentState() { return AGENT_IDLE; }
float agentLevel() { return -96.0f; }
void agentTexts(String& user, String& reply) { user = reply = ""; }
void agentStatusJson(JsonObject o) { o["mic"] = false; }
void agentMicTest(uint8_t, uint8_t) {}

#endif  // BOARD_MIC_ES7210
