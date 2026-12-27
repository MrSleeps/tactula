#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
#include "deck_native.h"
#include "crash_log.h"
#include "deck_date_format.h"
#include "tactula_settings.h"
#include "deck_extensions.h"
#include "deck_ui.h"
#include "deck_config.h"
#include "deck_ha.h"
#include "tactula_module_sdk.h"
#include "esp_elf.h"
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include <cstring>
#include <sys/time.h>
#include <time.h>
#include <stdlib.h>
#include <algorithm>
#include <new>
#include <esp_system.h>
#include <esp_random.h>
#include "esp_memory_utils.h"
#include "debug_log.h"
#include "runtime_diagnostics.h"
#include "deck_native_runtime.h"
#include "deck_native_ha.h"
#include "deck_wall.h"
#include "deck_sd.h"
#include "agent.h"
#include "voice_orb_state.h"
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <PubSubClient.h>
#include <src/misc/cache/instance/lv_image_cache.h>
#include <freertos/stream_buffer.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>
#include <memory>

void deckModuleSelections(const String&,const String&,std::vector<String>&,bool);
namespace deckui {
int nativeThemeGet(tactula_native_theme*);
void nativeDisplayDimensions(uint32_t&,uint32_t&);
bool nativeTime24h();
void invalidateSwipeZones();
bool nativeToggleRender(lv_obj_t*,int,int,const char*,const char*,int,bool);
uint32_t nativeThemeColour(uint32_t);
const void* nativeThemeFont(uint32_t);
const void* nativeThemeIcon(const char*,uint32_t,uint32_t*);
bool nativeWeatherArtwork(lv_obj_t*,const char*,int,bool,uint32_t);
void nativeMediaOutputs(std::vector<String>&);
bool nativeMediaOutputAllowed(const String&);
}
namespace deck {
namespace {
constexpr const char* LEGACY_PATH="/native-module.elf";
constexpr const char* DIR="/native-modules";
constexpr size_t MAX_WIDGETS=16, MAX_ENTITIES=16;
// Calendar work is capped globally, including workers from unloaded modules.
std::atomic<unsigned> calendarWorkers{0};
struct NativeOption {
  String widget,key,label,values,initial;
  uint8_t entityLimit=0;
  bool reserves(const String& candidate) const {
    if(candidate==key)return true;
    for(unsigned i=0;i<entityLimit;++i)if(candidate==key+String(i))return true;
    return false;
  }
};
struct NativeWidget { String key,title,icon,value,secondaryTitle,secondary; int progress=-1; bool hasProgress=false, customRender=false, persistentRender=false; uint8_t width=2,height=1; uint16_t frameMs=0; bool detail=false; String detailOptions; };
struct SelectedWidget { String selection,key,value,secondaryTitle,secondary; int progress=-1; };
// Worker owns a shared reference, never a pointer into module executable/data.
// A stopped module drops its reference; the host worker may finish independently.
// Music browsing has its own single on-demand job. No changes to NativeIo,
// Instance, the registry cache or other modules' worker paths.
struct NativeIo;
struct MusicJob {
  String entity,kind,search;
  unsigned offset=0;
  int32_t token=0;
  std::shared_ptr<NativeIo> thumbnails[HA_MUSIC_ROWS];
  bool favorites=false,recent=false;
  HaMusicPage* page=nullptr;
  std::atomic<int> state{0};
  ~MusicJob(){heap_caps_free(page);}
};
std::shared_ptr<MusicJob> musicJob;
int32_t musicPageToken=0;
std::atomic<bool> musicWorkerActive{false};
void musicWorker(void* arg){
  {
    std::unique_ptr<std::shared_ptr<MusicJob>> holder(static_cast<std::shared_ptr<MusicJob>*>(arg));
    auto job=*holder;
    void* storage=heap_caps_malloc(sizeof(HaMusicPage),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(storage)job->page=new(storage) HaMusicPage{};
    const uint32_t started=millis();
    const bool ok=job->page&&haMusicPage(job->entity,job->kind,job->search,job->offset,job->favorites,job->recent,*job->page);
    debugSerial.printf("Native music: %s rows=%u duration=%lu ms stack_free=%u\n",
                       ok?"ready":"failed",ok?job->page->count:0,
                       static_cast<unsigned long>(millis()-started),
                       static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    job->state.store(ok?1:-1,std::memory_order_release);
  }
  musicWorkerActive.store(false,std::memory_order_release);
  vTaskDelete(nullptr);
}
struct NativeIo {
  enum Kind { Camera, Http, Tls, Jpeg, Artwork, MusicArtwork, Calendar } kind;
  String input;
  uint32_t width=0,height=0;
  uint16_t port=0;
  String ca;
  bool unverified=false;
  std::vector<uint8_t> request;
  size_t responseLength=0;
  uint8_t* data=nullptr;
  size_t length=0;
  std::atomic<int> state{0}; // 0 pending, 1 complete, -1 error
  uint8_t* jpegInput=nullptr;
  size_t jpegLength=0;
  ~NativeIo(){heap_caps_free(data);heap_caps_free(jpegInput);}
};
// The in-flight thumbnail retains only host-owned data, even across page changes/unload.
std::shared_ptr<NativeIo> musicThumbnailJob;
uint32_t musicThumbnailStarted=0;
void nativeIoWorker(void* arg) {
  {
    std::unique_ptr<std::shared_ptr<NativeIo>> holder(static_cast<std::shared_ptr<NativeIo>*>(arg));
    auto job=*holder;
    bool ok=false;
    if(job->kind==NativeIo::Jpeg) {
      job->length=static_cast<size_t>(job->width)*job->height*2;
      job->data=static_cast<uint8_t*>(heap_caps_malloc(job->length,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
      ok=job->data&&wallDecodeCamera(job->jpegInput,job->jpegLength,job->width,job->height,reinterpret_cast<uint16_t*>(job->data));
    } else if(job->kind==NativeIo::Camera||job->kind==NativeIo::Artwork||job->kind==NativeIo::MusicArtwork) {
      uint8_t* jpeg=nullptr;size_t length=0;
      if(job->kind==NativeIo::MusicArtwork?haMusicThumbnail(job->input,jpeg,length):
         job->kind==NativeIo::Artwork?haMediaArtwork(job->input,jpeg,length):haCameraSnapshot(job->input,jpeg,length)) {
        job->length=static_cast<size_t>(job->width)*job->height*2;
        job->data=static_cast<uint8_t*>(heap_caps_malloc(job->length,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        ok=job->data&&(job->kind!=NativeIo::Camera?wallDecodeArtwork(jpeg,length,job->width,job->height,reinterpret_cast<uint16_t*>(job->data)):wallDecodeCamera(jpeg,length,job->width,job->height,reinterpret_cast<uint16_t*>(job->data)));
      }
      if(job->kind==NativeIo::MusicArtwork)
        debugSerial.printf("Music art: download=%u bytes allocation=%s decode=%s\n",static_cast<unsigned>(length),job->data?"ok":"none",ok?"ok":"failed");
      heap_caps_free(jpeg);
    } else if(job->kind==NativeIo::Calendar) {
      job->length=sizeof(HaCalendarData);
      job->data=static_cast<uint8_t*>(heap_caps_calloc(1,job->length,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
      ok=job->data&&haCalendarFetch(job->input,job->width,job->height,
        *reinterpret_cast<HaCalendarData*>(job->data));
      calendarWorkers.fetch_sub(1);
    } else if(job->kind==NativeIo::Tls) {
      NetworkClientSecure tls;
      tls.setConnectionTimeout(2500);
      tls.setHandshakeTimeout(3);
      tls.setTimeout(3);
      if(job->unverified)tls.setInsecure();else tls.setCACert(job->ca.c_str());
      if(tls.connect(job->input.c_str(),job->port,2500)) {
        job->length=job->responseLength;
        job->data=static_cast<uint8_t*>(heap_caps_malloc(job->length?job->length:1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
        if(job->data&&(!job->request.size()||tls.write(job->request.data(),job->request.size())==job->request.size())) {
          size_t got=0;const uint32_t started=millis();
          while(got<job->length && millis()-started<3000) {
            int avail=tls.available();
            if(avail>0) {
              int count=tls.read(job->data+got,std::min<size_t>(avail,job->length-got));
              if(count<=0)break;
              got+=count;
            } else if(!tls.connected())break;
            else vTaskDelay(pdMS_TO_TICKS(10));
          }
          ok=got==job->length;
        }
      }
      tls.stop();
    } else {
      HTTPClient http;
      http.setConnectTimeout(2500);http.setTimeout(2500);
      http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
      if(http.begin(job->input)) {
        int code=http.GET();int length=http.getSize();
        // Require a known bounded Content-Length, never allocate from an unbounded stream.
        if(code>=200&&code<300&&length>=0&&length<=32768) {
          job->length=length;
          job->data=static_cast<uint8_t*>(heap_caps_malloc(length?length:1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
          if(job->data) {
            auto* stream=http.getStreamPtr();
            ok=length==0||(stream&&stream->readBytes(job->data,length)==static_cast<size_t>(length));
          }
        }
        http.end();
      }
    }
    job->state.store(ok?1:-1,std::memory_order_release);
  }
  vTaskDelete(nullptr);
}
// MQTT worker is entirely host code. It owns its client, copied credentials,
// queues and subscriptions; unloading never leaves module callbacks behind.
constexpr size_t MQTT_MAX_PAYLOAD=32768, MQTT_MAX_TOPIC=192;
constexpr unsigned MQTT_MAX_SESSIONS=2;
std::atomic<unsigned> mqttWorkers{0};
struct NativeMqttPacket {
  String topic;
  uint8_t* bytes=nullptr;
  size_t length=0;
  bool subscribe=false;
  ~NativeMqttPacket(){heap_caps_free(bytes);}
};
struct NativeMqtt {
  String host,clientId,user,password,ca;
  uint16_t port=0;
  bool unverified=false;
  std::atomic<bool> stop{false};
  std::atomic<int> state{0};
  QueueHandle_t commands=nullptr,incoming=nullptr;
  ~NativeMqtt(){
    NativeMqttPacket* p=nullptr;
    if(commands){while(xQueueReceive(commands,&p,0)==pdTRUE)delete p;vQueueDelete(commands);}
    if(incoming){while(xQueueReceive(incoming,&p,0)==pdTRUE)delete p;vQueueDelete(incoming);}
  }
};
NativeMqttPacket* makeMqttPacket(const char* topic,const void* data,size_t length,bool sub=false) {
  if(!topic||!topic[0]||strnlen(topic,MQTT_MAX_TOPIC+1)>MQTT_MAX_TOPIC||length>MQTT_MAX_PAYLOAD||(!data&&length))return nullptr;
  auto* p=new(std::nothrow) NativeMqttPacket;
  if(!p)return nullptr;
  p->topic=topic;p->length=length;p->subscribe=sub;
  if(length){
    p->bytes=static_cast<uint8_t*>(heap_caps_malloc(length,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if(!p->bytes){delete p;return nullptr;}
    memcpy(p->bytes,data,length);
  }
  return p;
}
void nativeMqttWorker(void* arg) {
  {
    std::unique_ptr<std::shared_ptr<NativeMqtt>> holder(static_cast<std::shared_ptr<NativeMqtt>*>(arg));
    auto job=*holder;
    NetworkClientSecure tls;
    tls.setConnectionTimeout(2500);tls.setHandshakeTimeout(3);tls.setTimeout(3);
    if(job->unverified)tls.setInsecure();else tls.setCACert(job->ca.c_str());
    PubSubClient mqtt(tls);
    mqtt.setServer(job->host.c_str(),job->port);
    mqtt.setSocketTimeout(3);mqtt.setKeepAlive(20);
    std::vector<String> subscriptions;
    if(mqtt.setBufferSize(MQTT_MAX_PAYLOAD+MQTT_MAX_TOPIC+16)) {
      mqtt.setCallback([&job](char* topic,uint8_t* bytes,unsigned int length){
        if(job->stop.load())return;
        auto* p=makeMqttPacket(topic,bytes,length);
        if(p&&xQueueSend(job->incoming,&p,0)!=pdTRUE)delete p;
      });
      uint32_t lastAttempt=millis()-5000;
      while(!job->stop.load()) {
        if(!mqtt.connected()&&millis()-lastAttempt>=5000) {
          lastAttempt=millis();job->state.store(0);
          bool ok=job->user.length()?mqtt.connect(job->clientId.c_str(),job->user.c_str(),job->password.c_str()):mqtt.connect(job->clientId.c_str());
          job->state.store(ok?1:-1);
          if(ok)for(const auto& topic:subscriptions)mqtt.subscribe(topic.c_str());
          else tls.stop();
        }
        NativeMqttPacket* raw=nullptr;
        if(xQueueReceive(job->commands,&raw,0)==pdTRUE) {
          std::unique_ptr<NativeMqttPacket> p(raw);
          if(p->subscribe) {
            if(std::find(subscriptions.begin(),subscriptions.end(),p->topic)==subscriptions.end()&&subscriptions.size()<8)subscriptions.push_back(p->topic);
            if(mqtt.connected())mqtt.subscribe(p->topic.c_str());
          } else if(mqtt.connected())mqtt.publish(p->topic.c_str(),p->bytes,p->length,false);
        }
        if(mqtt.connected()) {if(!mqtt.loop())job->state.store(-1);}
        else if(job->state.load()==1)job->state.store(-1);
        vTaskDelay(pdMS_TO_TICKS(20));
      }
    }
    mqtt.disconnect();tls.stop();job->state.store(-1);
  }
  mqttWorkers.fetch_sub(1);
  vTaskDelete(nullptr);
}
// Host-owned TLS streaming transport; the module implements framing and auth.
std::atomic<unsigned> streamWorkers{0};
struct NativeStream {
  String host,ca;
  uint16_t port=0;
  bool unverified=false;
  std::atomic<bool> stop{false};
  std::atomic<int> state{0};
  StreamBufferHandle_t rx=nullptr,tx=nullptr;
  ~NativeStream(){if(rx)vStreamBufferDelete(rx);if(tx)vStreamBufferDelete(tx);}
};
void nativeStreamWorker(void* arg) {
  {
    std::unique_ptr<std::shared_ptr<NativeStream>> holder(static_cast<std::shared_ptr<NativeStream>*>(arg));
    auto job=*holder;
    NetworkClientSecure tls;
    tls.setConnectionTimeout(2500);tls.setHandshakeTimeout(3);tls.setTimeout(3);
    if(job->unverified)tls.setInsecure();else tls.setCACert(job->ca.c_str());
    if(!job->stop.load()&&tls.connect(job->host.c_str(),job->port,2500)) {
      job->state.store(1);
      uint8_t buffer[1024];
      while(!job->stop.load()) {
        size_t sent=xStreamBufferReceive(job->tx,buffer,sizeof(buffer),0);
        if(sent&&tls.write(buffer,sent)!=sent)break;
        int available=tls.available();
        size_t room=xStreamBufferSpacesAvailable(job->rx);
        if(available>0&&room) {
          int count=tls.read(buffer,std::min<size_t>(std::min<size_t>(available,room),sizeof(buffer)));
          if(count<=0||xStreamBufferSend(job->rx,buffer,count,0)!=static_cast<size_t>(count))break;
        } else if(available<=0&&!tls.connected())break;
        vTaskDelay(pdMS_TO_TICKS(10));
      }
    }
    tls.stop();job->state.store(-1);
  }
  streamWorkers.fetch_sub(1);vTaskDelete(nullptr);
}
// The descriptor address is stable for the entire LVGL image object's lifetime.
struct NativeImage {
  lv_obj_t* object=nullptr;
  lv_image_dsc_t descriptor{};
  uint8_t* data=nullptr;
  ~NativeImage(){if(data){lv_image_cache_drop(&descriptor);heap_caps_free(data);}}
};
struct NativeCard {String key,title,help;};
struct CalendarSlot {
  String entity;
  uint32_t from=0,to=0,used=0,attempt=0,updated=0;
  bool tried=false,failed=false;
  std::shared_ptr<NativeIo> pending,ready;
};
struct CalendarCache { CalendarSlot slots[8]; uint32_t generation=0; };
struct NativeAttribute {String attribute,member;bool array=false;uint16_t textLimit=128;};
struct NativeField {String key,label,kind,initial,options,card;uint32_t minimum=0,maximum=0;bool perDevice=false;};
struct Instance {
  esp_elf_t elf{};
  NativeRuntimeContext runtime;
  NativeHaContext* ha=nullptr;
  bool running=false, inCall=false, voiceListening=false, voiceRegistered=false;
  const uint8_t* voiceCandidate=nullptr;
  size_t voiceCandidateSize=0;
  bool voiceCandidateValid=false, voicePreferenceAware=false;
  using VoiceProcess=int (*)(const int16_t*,size_t,uint32_t,uint32_t);
  VoiceProcess voiceProcess=nullptr;
  tactula_session_run sessionRun=nullptr;
  tactula_voice_settings_control settingsControl=nullptr;
  std::unique_ptr<NativeRuntimeContext> sessionRuntime;
  const char* voiceWorkerError=nullptr;
  std::unique_ptr<NativeRuntimeContext> voiceRuntime;
  TaskHandle_t voiceTask=nullptr; // main-loop ownership only
  std::atomic<bool> voiceStop{false},voiceExited{true},voiceFault{false};
  std::atomic<uint32_t> voiceFrames{0},voiceStackFree{0};
  String installedId,id,title,icon,entity,value,config;
  String globalWidget; char globalText[25]{}; uint32_t globalCount=0;
  NativeWidget widgets[MAX_WIDGETS];
  size_t widgetCount=0;
  String settingLabel,settingIntegration,menuSection,menuTitle;
  std::vector<NativeField> fields;
  std::vector<NativeOption> widgetOptions;
  String activeOptions,activeWidget;
  // Parse the list's bounded option object lazily, once per native callback.
  // No per-widget image or entity-list cache survives the callback.
  JsonDocument activeListOptions;
  bool activeListParsed=false,activeListValid=false;
  std::vector<NativeCard> cards;
  String activeCard;
  JsonDocument livePage;
  JsonDocument connections;
  bool webActionDone=false;
  bool mqttCommandsEnabled=false;
  bool voiceOrbEnabled=false;
  std::unique_ptr<voice_orb::Remote> voiceOrb;
  voice_orb::CaptionBaseline orbHeard,orbReply;
  uint32_t orbHaPoll=0;
  uint8_t orbPairStatus=0;
  bool mqttStateEnabled=false, mqttStateBuilding=false;
  JsonDocument mqttStateDraft, timerMirrors;
  uint32_t timerMirrorsAt=0, mirrorRequestAt=0, mirrorRequestId=0;
  String mirrorRequestKey, mirrorRequestAction;
  uint32_t mirrorRequestNumber=0;
  String mqttState;
  uint32_t mqttStateAt=0,mqttStateInstance=0;
  struct MqttCommand { String action,text; uint32_t number,received; };
  std::vector<MqttCommand> mqttCommands;
  JsonDocument fieldValues;
  size_t selectionLimit=0;
  bool settingIsEntity=false;
  String defaultEntityField, discoveryArray;
  bool entityPolicy=false;
  std::vector<NativeAttribute> attributes;
  std::vector<String> selections;
  std::vector<SelectedWidget> selectedValues;
  std::vector<String> entities;
  tactula_native_exchange* exchange=nullptr;
  uint32_t activeEvent=0,lastTick=0,calls=0;
  bool copyText(const char*,char*,size_t);
  int registerWidget(const char*,const char*,const char*,const char*);
  int readSensor(const char*,char*,size_t);
  int publishText(const char*);
  int exchangeCall(uint32_t);
  bool renderDone=false;
  uint8_t detailRequest=0; // one widget index + 1, consumed after ACTION
  lv_obj_t* activeRoot=nullptr;
  uint32_t activePhase=0;
  std::shared_ptr<NativeIo> cameraJob,httpJob,tlsJob;
  std::unique_ptr<CalendarCache> calendar; // allocated only by a calendar consumer
  int calendarRead(const String& entity,tactula_native_exchange&);
  std::shared_ptr<NativeMqtt> mqttSessions[MQTT_MAX_SESSIONS];
  std::shared_ptr<NativeStream> stream;
  std::vector<std::unique_ptr<NativeImage>> images;
  struct Surface { lv_obj_t* tile; lv_obj_t* root; String key,selection; int width=0,height=0; uint32_t lastFrame=0; uint32_t pendingAction=0; String options; lv_obj_t* dragArc=nullptr; bool dragging=false,dragChanged=false,detail=false; uint32_t haVersion=0; bool haKnown=false; bool inheritsMediaDefault=false; lv_obj_t* secondDrag=nullptr; lv_obj_t* activeDrag=nullptr; String mediaOrigin; std::vector<String> mediaOutputs; bool explicitDetail=false; };
  std::vector<Surface> surfaces;
  int invoke(uint32_t, const char* widget=nullptr, const char* selection=nullptr, lv_obj_t* root=nullptr, int width=0, int height=0, uint32_t phase=TACTULA_RENDER_REPAINT,uint32_t action=0,const String& options=String());
  bool render(const String&,const String&,bool,lv_obj_t*,int,int,const String&,bool detail=false,bool explicitDetail=false);
  void clearSurfaces();
  void resetView();
  bool view(const String&,ModuleWidgetView&,const String&,bool);
  void appendWidgets(JsonArray);
  void status(JsonObject);
};
Instance* slots[NATIVE_MODULE_CAPACITY]{};
Instance* current=nullptr;
constexpr const char* BOOT_GUARD="/native-autostart.pending";
bool bootChecked=false, bootBlocked=false, bootArmed=false, bootFinished=false;
uint32_t firstTick=0, lastAutoStart=0, bootStableSince=0;
std::vector<String> bootQueue, bootInstalled;
size_t bootIndex=0;
struct Settings { bool autostart=false; String config; };
struct StartError { String id,message; };
std::vector<StartError> startErrors;
uint32_t entityRevision=1, rev=1, menuRevision=1, storageRevision=1;
bool slug(const char*);
bool validEntity(const char*);
bool validId(const String& id) { return id.length()>0 && id.length()<32 && slug(id.c_str()); }
String pathFor(const String& id) { return id=="legacy"?String(LEGACY_PATH):String(DIR)+"/"+id+".elf"; }
bool validConfig(const String& value) {
  if(value.length()>=64)return false;
  for(size_t i=0;i<value.length();++i){char c=value[i];if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'))return false;}
  return true;
}
// The media player default is an HA entity, not a legacy device prefix.
bool validModuleConfig(const String& id,const String& value) {
  if(id=="media-player")return !value.length()||(value.length()<64&&value.startsWith("media_player.")&&validEntity(value.c_str()));
  return validConfig(value);
}
String widgetDefault(const String& id,const String& config) {
  if(id=="media-player"&&!config.length()&&validModuleConfig(id,audioSettings.defaultPlayer))
    return audioSettings.defaultPlayer;
  return config;
}
String resolvedSelection(const String& id,const String& config,const String& selection,bool selected) {
  // An empty Media Player selection is a live reference to the default.
  if(id=="media-player"&&!selection.length())return widgetDefault(id,config);
  return selected?selection:widgetDefault(id,config);
}
String moduleDefault(const Instance& m){
  if(m.defaultEntityField.length()){
    for(const auto& f:m.fields)if(f.key==m.defaultEntityField){
      const char* saved=m.fieldValues["_"][f.key].as<const char*>();
      String v=saved?String(saved):f.initial;
      return v.length()<64&&v.startsWith(m.settingIntegration+".")&&validEntity(v.c_str())?v:String();
    }
    return String();
  }
  return widgetDefault(m.id,m.config);
}
bool inheritsDefault(const Instance& m){return m.id=="media-player"||m.defaultEntityField.length()>0;}
String moduleSelection(const Instance& m,const String& selection,bool selected){
  return (!selected||(inheritsDefault(m)&&!selection.length()))?moduleDefault(m):selection;
}
// Explicit detail requests are bound to the source surface's effective
// selection, never to an entity or module supplied by the ELF.
bool explicitDetailSource(const Instance& m,const Instance::Surface& s) {
  if(!m.running||!m.settingIsEntity||s.detail||s.selection.length()>=64||
     !validEntity(s.selection.c_str())||!s.selection.startsWith(m.settingIntegration+"."))return false;
  const String fallback=moduleDefault(m);
  return (!s.inheritsMediaDefault||s.selection==fallback)&&
    (s.selection==fallback||std::find(m.selections.begin(),m.selections.end(),s.selection)!=m.selections.end());
}
// Entity selectors use HA entity IDs, unlike integration device selectors.
bool validFieldScope(const Instance& m,const String& scope) {
  if(!scope.length())return true; // global settings
  if(!m.settingIsEntity)return validConfig(scope);
  return scope.length()<64 && validEntity(scope.c_str()) &&
         scope.startsWith(m.settingIntegration+".");
}
String fieldPath(const String& id){return "/native-fields-"+id+".json";}
bool validFieldValue(const NativeField& f,const String& value){
  if(value.length()>128)return false;
  if(f.kind=="color"){
    if(value=="auto")return true;
    if(value.length()!=7||value[0]!='#')return false;
    for(size_t i=1;i<7;++i){char ch=value[i];if(!((ch>='0'&&ch<='9')||(ch>='a'&&ch<='f')||(ch>='A'&&ch<='F')))return false;}
    return true;
  }
  if(f.kind=="ha_entity")return !value.length()||(value.length()<(f.options=="assist_satellite"?HA_RAW_ID:64)&&value.startsWith(f.options+".")&&validEntity(value.c_str()));
  if(f.kind=="weather_entity")return !value.length()||(value.length()<64&&value.startsWith("weather.")&&validEntity(value.c_str()));
  if(f.kind=="camera")return !value.length()||(value.startsWith("camera.")&&validEntity(value.c_str()));
  if(f.kind=="number"){
    if(!value.length()||value.length()>9)return false;
    for(size_t i=0;i<value.length();++i)if(value[i]<'0'||value[i]>'9')return false;
    uint32_t n=value.toInt();return n>=f.minimum&&n<=f.maximum;
  }
  if(f.kind=="select"){
    int at=0;while(at<(int)f.options.length()){
      int end=f.options.indexOf('|',at);if(end<0)end=f.options.length();
      if(value==f.options.substring(at,end))return true;at=end+1;
    }return false;
  }
  if(f.kind=="checkbox")return value=="0"||value=="1";
  if(f.kind=="media_player")return !value.length()||(value.length()<64&&value.startsWith("media_player.")&&validEntity(value.c_str()));
  if(f.kind=="sound"){
    for(size_t i=0;i<value.length();++i)if(static_cast<unsigned char>(value[i])<32)return false;
    return true;
  }
  return f.kind=="text"||f.kind=="password";
}
String settingsPath(const String& id) { return String("/native-settings-")+id+".json"; }
Settings readSettings(const String& id) {
  Settings out;
  if(!LittleFS.exists(settingsPath(id))) return out;
  File file=LittleFS.open(settingsPath(id),"r");
  if(!file || file.size()>512) return out;
  JsonDocument d;
  if(deserializeJson(d,file) || !d.is<JsonObject>()) return out;
  out.autostart=d["autostart"]|false;
  out.config=d["config"]|"";
  if(!validModuleConfig(id,out.config)) return Settings{};
  return out;
}
bool writeSettings(const String& id,const Settings& settings) {
  JsonDocument d;d["autostart"]=settings.autostart;d["config"]=settings.config;
  const String path=settingsPath(id), tmp=path+".tmp";
  File file=LittleFS.open(tmp,"w");
  if(!file) return false;
  size_t expected=measureJson(d), written=serializeJson(d,file);
  file.close();
  if(written!=expected || !LittleFS.rename(tmp,path)) {LittleFS.remove(tmp);return false;}
  return true;
}
void setStartError(const String& id,const String& message) {
  ++rev;
  for(auto it=startErrors.begin();it!=startErrors.end();++it) if(it->id==id) {
    if(message.length()) it->message=message;else startErrors.erase(it);return;
  }
  if(message.length() && startErrors.size()<NATIVE_MODULE_CAPACITY) startErrors.push_back({id,message});
}
Instance* find(const String& id) {
  for (auto* m:slots) if(m && m->installedId==id) return m;
  return nullptr;
}
std::vector<String> installedIds() {
  std::vector<String> out;
  if (!deckFsReady()) return out;
  if (LittleFS.exists(LEGACY_PATH)) out.push_back("legacy");
  File dir=LittleFS.open(DIR);
  if (!dir || !dir.isDirectory()) return out;
  for (File file=dir.openNextFile();file;file=dir.openNextFile()) {
    String name=file.name();
    int slash=name.lastIndexOf('/');
    if(slash>=0) name=name.substring(slash+1);
    if (!file.isDirectory() && name.endsWith(".elf")) {
      name.remove(name.length()-4);
      if(validId(name) && name!="legacy") out.push_back(name);
    }
    file.close();
  }
  dir.close();
  return out;
}
int registerCallback(const char* i,const char* t,const char* ico,const char* e) {return current?current->registerWidget(i,t,ico,e):-1;}
int readCallback(const char* e,char* out,size_t cap) {return current?current->readSensor(e,out,cap):-1;}
int publishCallback(const char* v) {return current?current->publishText(v):-1;}
int exchangeCallback(uint32_t op) {return current?current->exchangeCall(op):-1;}
bool voiceProvider(){
#if defined(BOARD_IS_WAVESHARE_7B)
  return current&&current->inCall&&current->installedId=="voice-assist";
#else
  return false;
#endif
}
int nativeWakeModelRead(void* bytes,size_t capacity,uint32_t* settings){
  if(!voiceProvider()||!settings)return -1;
  if(current->activeEvent==TACTULA_NATIVE_MODEL_VALIDATE){
    size_t size=current->voiceCandidateSize;
    if(!current->voiceCandidate||!size)return -1;
    agentModuleWakeSettings(settings);
    if(!bytes)return capacity==0?int(size):-1;
    if(capacity<size)return -1;
    memcpy(bytes,current->voiceCandidate,size);return int(size);
  }
  if(current->activeEvent!=TACTULA_NATIVE_START&&current->activeEvent!=TACTULA_NATIVE_ACTION&&current->activeEvent!=TACTULA_NATIVE_TICK)return -1;
  if(!wallOnSd()&&!deckFsReady())return -1;
  File f=wallFs().open(wallOnSd()?sdLayout().wakeModel:"/wake-model.tflite","r");
  if(!f)return -1;
  size_t size=f.size();
  if(size<8||size>256*1024){f.close();return -1;}
  agentModuleWakeSettings(settings);
  if(!bytes){f.close();return capacity==0?int(size):-1;}
  if(capacity<size){f.close();return -1;}
  size_t n=f.read(static_cast<uint8_t*>(bytes),size);f.close();
  return n==size?int(size):-1;
}
int nativeWakeWorkerRegister(Instance::VoiceProcess process){
#if defined(BOARD_IS_WAVESHARE_7B)
  if(!voiceProvider()||current->activeEvent!=TACTULA_NATIVE_START||!process||current->voiceProcess)return -1;
  const uintptr_t ptr=reinterpret_cast<uintptr_t>(process);
  // P4 uses the contiguous PT_LOAD segment loader, not the Xtensa
  // mirrored-bus .text section loader. sec[TEXT] is not populated here.
  const uintptr_t base=esp_elf_runtime_base(&current->elf);
  const size_t span=current->elf.segment_size;
  if(!base||!span||ptr<base||ptr-base>=span||(ptr&1)){
    current->voiceWorkerError="Voice worker callback is outside the loaded P4 ELF segment";
    debugSerial.printf("Native voice: rejected callback=%p base=%p span=%u\n",
      (void*)ptr,(void*)base,(unsigned)span);
    return -1;
  }
  current->voiceRuntime.reset(new(std::nothrow) NativeRuntimeContext{});
  if(!current->voiceRuntime){
    current->voiceWorkerError="Cannot allocate voice worker runtime";
    return -1;
  }
  debugSerial.println("Native voice: worker callback registered");
  current->voiceProcess=process;return 0;
#else
  (void)process;return -1;
#endif
}
int nativeSessionRegister(tactula_session_run run){
#if defined(BOARD_IS_WAVESHARE_7B)
  if(!voiceProvider()||current->activeEvent!=TACTULA_NATIVE_START||!run||current->sessionRun)return -1;
  const uintptr_t p=reinterpret_cast<uintptr_t>(run),base=esp_elf_runtime_base(&current->elf);
  if(!base||p<base||p-base>=current->elf.segment_size||(p&1))return -1;
  current->sessionRuntime.reset(new(std::nothrow) NativeRuntimeContext{});
  if(!current->sessionRuntime)return -1;
  current->sessionRun=run;return 0;
#else
  (void)run;return -1;
#endif
}
int nativeVoiceSettingsRegister(tactula_voice_settings_control control){
#if defined(BOARD_IS_WAVESHARE_7B)
  if(!voiceProvider()||current->activeEvent!=TACTULA_NATIVE_START||!control||current->settingsControl)return -1;
  const uintptr_t p=reinterpret_cast<uintptr_t>(control),base=esp_elf_runtime_base(&current->elf);
  if(!base||p<base||p-base>=current->elf.segment_size||(p&1))return -1;
  current->settingsControl=control;return 0;
#else
  (void)control;return -1;
#endif
}
int nativeVoiceSettingsThunk(void* owner,const tactula_voice_settings_api* api,uint32_t op,uint32_t busy,tactula_voice_preferences* prefs,char* error,size_t cap){
  auto* m=static_cast<Instance*>(owner);bool nested=current==m;
  if(current&&!nested)return -1;
  if(!nested)nativeRuntimeSelect(&m->runtime);
  int result=m->settingsControl(api,op,busy,prefs,error,cap);
  if(!nested)nativeRuntimeSelect(nullptr);
  return result;
}
void nativeSessionThunk(void* owner,const tactula_session_api* api,const tactula_session_config* cfg){
  auto* m=static_cast<Instance*>(owner);
  nativeRuntimeSelectWorker(m->sessionRuntime.get(),1);
  m->sessionRun(api,cfg);
  if(m->sessionRuntime->overflow)m->voiceFault.store(true);
  nativeRuntimeSelectWorker(nullptr,1);
}
void voiceAudioWorker(void* owner){
  auto* m=static_cast<Instance*>(owner);
  nativeRuntimeSelectWorker(m->voiceRuntime.get());
  int16_t pcm[960];
  while(!m->voiceStop.load(std::memory_order_acquire)){
    uint32_t epoch=0,dropped=0;
    int n=agentModuleWakeFrame(pcm,960,&epoch,&dropped);
    if(n==0){vTaskDelay(1);continue;}
    if(n!=960){
      if(!m->voiceStop.load())m->voiceFault.store(true);
      break;
    }
    if(m->voiceStop.load())break;
    int result=m->voiceProcess(pcm,960,epoch,dropped);
    m->voiceFrames.fetch_add(1,std::memory_order_relaxed);
    m->voiceStackFree.store(uxTaskGetStackHighWaterMark(nullptr),std::memory_order_relaxed);
    if(result<0||m->voiceRuntime->overflow){m->voiceFault.store(true);break;}
    if(result==1&&!m->voiceStop.load()&&agentModuleWakeDetected(epoch))
      debugSerial.println("Native module: Voice Assist: wake detected; starting Assist");
    // Give other core-0 work a chance to run even while draining a backlog.
    vTaskDelay(1);
  }
  nativeRuntimeSelectWorker(nullptr);
  // No ELF code or Instance access after publishing completion.
  m->voiceExited.store(true,std::memory_order_release);
  vTaskDelete(nullptr);
}
bool startVoiceWorker(Instance& m){
  if(!m.voiceProcess||!m.voiceRuntime||m.voiceTask)return false;
  m.voiceStop=false;m.voiceExited=false;m.voiceFault=false;m.voiceFrames=0;m.voiceStackFree=0;
  // Arduino UI loop runs on core 1 on this P4 target; use core 0 at low
  // priority. The capture/conversation task stays independent at priority 3.
  if(xTaskCreatePinnedToCore(voiceAudioWorker,"native-voice",16384,&m,2,&m.voiceTask,0)!=pdPASS){
    m.voiceTask=nullptr;m.voiceExited=true;return false;
  }
  debugSerial.println("Native voice: inference worker started");
  return true;
}
void stopVoiceWorker(Instance& m){
  // Stop producer and invalidate queued detections before waiting on ELF.
  m.voiceStop.store(true,std::memory_order_release);
  if(m.voiceListening){agentModuleWakeStop();m.voiceListening=false;}
  if(!m.voiceTask)return;
  const uint32_t start=millis();
  while(!m.voiceExited.load(std::memory_order_acquire)){
    if(millis()-start>3000){
      // Never delete an executing ELF or destroy its model. Panic recovery
      // suppresses module autostart if a trusted callback is stuck.
      debugSerial.println("Native voice: worker failed to exit; aborting safely");
      abort();
    }
    vTaskDelay(1);
  }
  m.voiceTask=nullptr;
  debugSerial.println("Native voice: inference worker joined");
}
int nativeWakeListen(uint32_t enable){
  if(!voiceProvider()||enable>1)return -1;
  if(enable){
    if(current->activeEvent!=TACTULA_NATIVE_START&&current->activeEvent!=TACTULA_NATIVE_ACTION&&current->activeEvent!=TACTULA_NATIVE_TICK)return -1;
    if(current->voiceListening)return 0;
    if(!current->voiceProcess||!agentModuleWakeStart())return -1;
    current->voiceListening=true;
    if(!startVoiceWorker(*current)){stopVoiceWorker(*current);return -1;}
    return 0;
  }
  stopVoiceWorker(*current);return 0;
}
int nativeWakeFrame(int16_t* pcm,size_t capacity,uint32_t* epoch,uint32_t* dropped){
  if(!voiceProvider()||!current->voiceListening||current->activeEvent!=TACTULA_NATIVE_AUDIO)return -1;
  return agentModuleWakeFrame(pcm,capacity,epoch,dropped);
}
int nativeWakeDetected(uint32_t epoch){
  if(!voiceProvider()||!current->voiceListening||current->activeEvent!=TACTULA_NATIVE_AUDIO)return -1;
  return agentModuleWakeDetected(epoch)?0:-1;
}
int nativeWakePreference(){
  if(!voiceProvider())return -1;
  if(current->activeEvent==TACTULA_NATIVE_START)current->voicePreferenceAware=true;
  return int(agentModuleWakePreference());
}
int nativeWakeSetEnabled(uint32_t enabled){
  if(!voiceProvider()||current->activeEvent!=TACTULA_NATIVE_ACTION||enabled>1)return -1;
  uint32_t values[4];agentModuleWakeSettings(values);String error;
  return agentWakeConfigure(enabled!=0,values[0],values[1],values[2],values[3],error)?0:-1;
}
int nativeWakeValidationResult(uint32_t valid){
  if(!voiceProvider()||current->activeEvent!=TACTULA_NATIVE_MODEL_VALIDATE||valid>1)return -1;
  current->voiceCandidateValid=valid!=0;return 0;
}
// Xtensa executable PSRAM uses a separate instruction-bus alias. Translate
// only pointers into this loaded image; never dereference an I-bus byte pointer.
bool Instance::copyText(const char* input,char* out,size_t cap) {
  if (!input || !cap) return false;
  uintptr_t ptr=reinterpret_cast<uintptr_t>(input);
  uintptr_t exec=esp_elf_runtime_base(&elf);
  const auto& text=elf.sec[ELF_SEC_TEXT];
  size_t available=cap;
  if (exec && ptr>=exec && ptr-exec<text.size) {
    size_t offset=ptr-exec;
    ptr=text.addr+offset;
    available=std::min(available,size_t(text.size-offset));
  }
  // Check each byte before reading, including a possible region boundary.
  for (size_t j=0;j<available;++j) {
    const char* p=reinterpret_cast<const char*>(ptr+j);
    if (!esp_ptr_byte_accessible(p)) return false;
    out[j]=*p;
    if (!out[j]) return true;
  }
  return false;
}
int Instance::registerWidget(const char* i,const char* t,const char* ico,const char* e) {
  if (!inCall || !i || !t || !ico || !e || id.length()) return -1;
  debugSerial.printf("Native register: id=%p title=%p icon=%p entity=%p text=%p exec=%p\n",
    (const void*)i,(const void*)t,(const void*)ico,(const void*)e,
    (void*)elf.sec[ELF_SEC_TEXT].addr,(void*)esp_elf_runtime_base(&elf));
  char ib[32],tb[49],icob[65],eb[HA_RAW_ID];
  if (!copyText(i,ib,sizeof(ib)) || !copyText(t,tb,sizeof(tb)) ||
      !copyText(ico,icob,sizeof(icob)) || !copyText(e,eb,sizeof(eb))) {
    debugSerial.println("Native register: unreadable or unterminated module string");
    return -1;
  }
  i=ib; t=tb; ico=icob; e=eb;
  if ((installedId!="legacy" && installedId!=i) || !validId(i) || strlen(t)>48 || strlen(ico)>64 ||
      strncmp(e,"sensor.",7) || strlen(e)>=HA_RAW_ID || strlen(e)<=7) return -1;
  for (const char* p=e+7;*p;++p) if (!((*p>='a'&&*p<='z')||(*p>='0'&&*p<='9')||*p=='_')) return -1;
  id=i; title=t; icon=ico; entity=e; ++rev;
  return 0;
}
int Instance::readSensor(const char* e,char* out,size_t cap) {
  char eb[HA_RAW_ID];
  if (!inCall || !e || !out || !cap || !copyText(e,eb,sizeof(eb)) || entity!=eb) return -1;
  HaEntity state;
  if (haLink()!=HA_CONNECTED || !haGetEntity(entity,state) || !state.known ||
      state.state=="unknown" || state.state=="unavailable") return -1;
  if (state.state.length()>=cap) return -1;
  for (size_t j=0;j<=state.state.length();++j)
    if (!esp_ptr_byte_accessible(out+j)) return -1;
  memcpy(out,state.state.c_str(),state.state.length()+1);
  return 0;
}
int Instance::publishText(const char* text) {
  char buf[129];
  if (!inCall || !id.length() || !copyText(text,buf,sizeof(buf))) return -1;
  if (value!=buf) { value=buf; ++rev; }
  return 0;
}
bool slug(const char* s) {
  if (!*s) return false;
  for (;*s;++s) if (!((*s>='a'&&*s<='z')||(*s>='0'&&*s<='9')||*s=='_'||*s=='-')) return false;
  return true;
}
bool validEntity(const char* s) {
  const char* dot=strchr(s,'.');
  if (!dot || dot==s || !dot[1]) return false;
  for (const char* p=s;*p;++p)
    if (p!=dot && !((*p>='a'&&*p<='z')||(*p>='0'&&*p<='9')||*p=='_')) return false;
  return true;
}
template<size_t N> bool terminated(const char (&s)[N]) { return memchr(s,0,N)!=nullptr; }
// All event handlers belong to firmware. Only numeric action IDs survive render.
void nativeClick(lv_event_t* event) {
  auto* target=static_cast<lv_obj_t*>(lv_event_get_current_target(event));
  uint32_t action=static_cast<uint32_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
  for(auto* m:slots)if(m&&m->running)for(auto& surface:m->surfaces)
    for(auto* p=target;p;p=lv_obj_get_parent(p))if(p==surface.root) {
      surface.pendingAction=action;return;
    }
}
void nativeDropdownEvent(lv_event_t* ev) {
  auto* obj=static_cast<lv_obj_t*>(lv_event_get_current_target(ev));
  const uint32_t base=static_cast<uint32_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(ev)));
  for(auto* m:slots)if(m&&m->running)for(auto& surface:m->surfaces)
    for(auto* p=obj;p;p=lv_obj_get_parent(p))if(p==surface.root){
      surface.pendingAction=base+lv_dropdown_get_selected(obj);return;
    }
}
void nativeArcEvent(lv_event_t* ev) {
  auto* obj=static_cast<lv_obj_t*>(lv_event_get_current_target(ev));
  const uint32_t base=static_cast<uint32_t>(reinterpret_cast<uintptr_t>(lv_event_get_user_data(ev)));
  for(auto* m:slots)if(m&&m->running)for(auto& surface:m->surfaces)if(surface.dragArc==obj||surface.secondDrag==obj){
    switch(lv_event_get_code(ev)){
      case LV_EVENT_PRESSED: surface.activeDrag=obj;surface.dragging=true;surface.dragChanged=false;break;
      case LV_EVENT_VALUE_CHANGED: if(surface.activeDrag==obj&&surface.dragging)surface.dragChanged=true;break;
      case LV_EVENT_RELEASED:
        if(surface.activeDrag==obj&&surface.dragging&&surface.dragChanged&&lv_obj_has_flag(obj,LV_OBJ_FLAG_CLICKABLE))
          surface.pendingAction=base+static_cast<uint32_t>(std::clamp<int32_t>((lv_obj_check_type(obj,&lv_slider_class)?lv_slider_get_value(obj):lv_arc_get_value(obj)),0,1000));
        surface.activeDrag=nullptr;surface.dragging=false;surface.dragChanged=false;surface.lastFrame=millis()-1000;break;
      case LV_EVENT_PRESS_LOST: surface.activeDrag=nullptr;surface.dragging=false;surface.dragChanged=false;surface.lastFrame=millis()-1000;break;
      default:break;
    }
    return;
  }
}
int bindNativeClick(void* child,uint32_t action) {
  if(!current||!current->inCall||current->activeEvent!=TACTULA_NATIVE_RENDER||
     !current->activeRoot||!child||!action||
     (current->activePhase!=TACTULA_RENDER_CREATE&&current->activePhase!=TACTULA_RENDER_REPAINT))return -1;
  auto* obj=static_cast<lv_obj_t*>(child);
  bool owned=false;
  for(auto* p=obj;p;p=lv_obj_get_parent(p))if(p==current->activeRoot){owned=true;break;}
  if(!owned)return -1;
  lv_obj_add_flag(obj,LV_OBJ_FLAG_CLICKABLE);
  if(lv_obj_check_type(obj,&lv_keyboard_class)||lv_obj_check_type(obj,&lv_textarea_class))
    lv_obj_add_event_cb(obj,nativeClick,LV_EVENT_READY,reinterpret_cast<void*>(static_cast<uintptr_t>(action)));
  else if(lv_obj_check_type(obj,&lv_dropdown_class))lv_obj_add_event_cb(obj,nativeDropdownEvent,LV_EVENT_VALUE_CHANGED,reinterpret_cast<void*>(static_cast<uintptr_t>(action)));
  else lv_obj_add_event_cb(obj,nativeClick,LV_EVENT_SHORT_CLICKED,reinterpret_cast<void*>(static_cast<uintptr_t>(action)));
  return 0;
}
int startNativeIo(std::shared_ptr<NativeIo>& slot,NativeIo::Kind kind,const char* input,uint32_t w=0,uint32_t h=0) {
  if(slot||(kind==NativeIo::Calendar&&calendarWorkers.load()))return -1;
  auto job=std::shared_ptr<NativeIo>(new(std::nothrow) NativeIo);
  if(!job)return -1;
  job->kind=kind;job->input=input;job->width=w;job->height=h;
  auto* holder=new(std::nothrow) std::shared_ptr<NativeIo>(job);
  if(!holder)return -1;
  const bool calendar=kind==NativeIo::Calendar;
  if(calendar)calendarWorkers.fetch_add(1);
  if(xTaskCreatePinnedToCore(nativeIoWorker,"native_io",calendar?8192:6144,holder,1,nullptr,0)!=pdPASS){
    if(calendar)calendarWorkers.fetch_sub(1);
    delete holder;return -1;
  }
  slot=job;return 0;
}
int pollNativeIo(std::shared_ptr<NativeIo>& slot,void* bytes,size_t capacity,size_t* length) {
  if(!slot)return -1;
  int state=slot->state.load(std::memory_order_acquire);
  if(!state)return 0;
  if(state<0){slot.reset();return -1;}
  if(length)*length=slot->length;
  if(!bytes||capacity<slot->length)return -2;
  memcpy(bytes,slot->data,slot->length);slot.reset();return 1;
}
int cameraRequest(const char* entity,uint32_t w,uint32_t h) {
  if(!current||!current->inCall||!entity||strnlen(entity,129)>128||
     !w||!h||w>480||h>320)return -1;
  return startNativeIo(current->cameraJob,NativeIo::Camera,entity,w,h);
}
int cameraPoll(uint16_t* pixels,size_t capacity) {
  if(!current||!current->inCall||capacity>SIZE_MAX/2)return -1;
  return pollNativeIo(current->cameraJob,pixels,capacity*2,nullptr);
}
int nativeHttpGet(const char* url) {
  if(!current||!current->inCall||!url||strnlen(url,257)>256||strncmp(url,"http://",7))return -1;
  return startNativeIo(current->httpJob,NativeIo::Http,url);
}
int nativeHttpPoll(void* bytes,size_t capacity,size_t* length) {
  if(!current||!current->inCall)return -1;
  return pollNativeIo(current->httpJob,bytes,capacity,length);
}
bool boundedString(const char* value,size_t max) {return value&&strnlen(value,max+1)<=max;}
bool validTlsOptions(const char* host,uint16_t port,const char* ca,uint32_t unverified) {
  return boundedString(host,253)&&host[0]&&port&&unverified<=1&&
    (unverified?(!ca||boundedString(ca,8192)):(boundedString(ca,8192)&&ca[0]));
}
int nativeMqttOpen(const char* host,uint16_t port,const char* client,const char* user,const char* pass,const char* ca,uint32_t unverified) {
  if(!current||!current->inCall||current->activeEvent==TACTULA_NATIVE_STOP||
     !validTlsOptions(host,port,ca,unverified)||!boundedString(client,128)||!client[0]||
     (user&&!boundedString(user,128))||(pass&&!boundedString(pass,256)))return -1;
  unsigned index=0;
  while(index<MQTT_MAX_SESSIONS&&current->mqttSessions[index])++index;
  if(index==MQTT_MAX_SESSIONS||mqttWorkers.load()>=4)return -1;
  auto job=std::shared_ptr<NativeMqtt>(new(std::nothrow) NativeMqtt);
  if(!job)return -1;
  job->host=host;job->port=port;job->clientId=client;job->user=user?user:"";job->password=pass?pass:"";job->ca=ca?ca:"";job->unverified=unverified;
  job->commands=xQueueCreate(4,sizeof(NativeMqttPacket*));job->incoming=xQueueCreate(4,sizeof(NativeMqttPacket*));
  if(!job->commands||!job->incoming)return -1;
  auto* holder=new(std::nothrow) std::shared_ptr<NativeMqtt>(job);
  if(!holder)return -1;
  mqttWorkers.fetch_add(1);
  if(xTaskCreatePinnedToCore(nativeMqttWorker,"native_mqtt",8192,holder,1,nullptr,0)!=pdPASS){mqttWorkers.fetch_sub(1);delete holder;return -1;}
  current->mqttSessions[index]=job;return index+1;
}
NativeMqtt* getMqtt(int session) {
  if(!current||!current->inCall||session<1||session>static_cast<int>(MQTT_MAX_SESSIONS))return nullptr;
  return current->mqttSessions[session-1].get();
}
int nativeMqttStatus(int session) {auto* j=getMqtt(session);return j?j->state.load():-1;}
int queueMqtt(int session,const char* topic,const void* payload,size_t length,bool sub) {
  auto* j=getMqtt(session);
  if(!j||j->stop.load()||(!sub&&j->state.load()!=1))return -1;
  auto* p=makeMqttPacket(topic,payload,length,sub);
  if(!p)return -1;
  if(xQueueSend(j->commands,&p,0)!=pdTRUE){delete p;return -1;}
  return 0;
}
int nativeMqttSubscribe(int session,const char* topic){return queueMqtt(session,topic,nullptr,0,true);}
int nativeMqttPublish(int session,const char* topic,const void* data,size_t length){return queueMqtt(session,topic,data,length,false);}
int nativeMqttPoll(int session,char* topic,size_t topicCap,void* payload,size_t cap,size_t* length) {
  auto* j=getMqtt(session);if(!j)return -1;
  NativeMqttPacket* p=nullptr;
  if(xQueuePeek(j->incoming,&p,0)!=pdTRUE)return 0;
  if(length)*length=p->length;
  if(!topic||topicCap<=p->topic.length()||cap<p->length||(!payload&&p->length))return -2;
  if(xQueueReceive(j->incoming,&p,0)!=pdTRUE)return 0;
  strlcpy(topic,p->topic.c_str(),topicCap);if(p->length)memcpy(payload,p->bytes,p->length);delete p;return 1;
}
int nativeMqttClose(int session) {
  auto* j=getMqtt(session);if(!j)return -1;
  j->stop.store(true);current->mqttSessions[session-1].reset();return 0;
}
int nativeTlsExchange(const char* host,uint16_t port,const char* ca,uint32_t unverified,const void* request,size_t requestLength,size_t responseLength) {
  if(!current||!current->inCall||current->tlsJob||current->activeEvent==TACTULA_NATIVE_STOP||
     !validTlsOptions(host,port,ca,unverified)||requestLength>4096||responseLength>512*1024||(!request&&requestLength))return -1;
  auto job=std::shared_ptr<NativeIo>(new(std::nothrow) NativeIo);
  if(!job)return -1;
  job->kind=NativeIo::Tls;job->input=host;job->port=port;job->ca=ca?ca:"";job->unverified=unverified;job->responseLength=responseLength;
  if(requestLength){auto* p=static_cast<const uint8_t*>(request);job->request.assign(p,p+requestLength);}
  auto* holder=new(std::nothrow) std::shared_ptr<NativeIo>(job);
  if(!holder)return -1;
  if(xTaskCreatePinnedToCore(nativeIoWorker,"native_tls",8192,holder,1,nullptr,0)!=pdPASS){delete holder;return -1;}
  current->tlsJob=job;return 0;
}
int nativeTlsPoll(void* bytes,size_t capacity,size_t* length) {
  if(!current||!current->inCall)return -1;
  return pollNativeIo(current->tlsJob,bytes,capacity,length);
}
void nativeImageDeleted(lv_event_t* event) {
  auto* owner=static_cast<Instance*>(lv_event_get_user_data(event));
  auto* obj=static_cast<lv_obj_t*>(lv_event_get_current_target(event));
  auto& images=owner->images;
  // LVGL DELETE runs before the object is freed; detach source before freeing pixels.
  for(auto it=images.begin();it!=images.end();++it)if((*it)->object==obj) {
    lv_image_set_src(obj,nullptr);images.erase(it);return;
  }
}
int nativeImageSet(void* image,const uint16_t* pixels,uint32_t width,uint32_t height) {
  if(!current||!current->inCall||current->activeEvent!=TACTULA_NATIVE_RENDER||!current->activeRoot||!image)return -1;
  auto* obj=static_cast<lv_obj_t*>(image);
  if(!lv_obj_check_type(obj,&lv_image_class))return -1;
  bool owned=false;
  for(auto* p=obj;p;p=lv_obj_get_parent(p))if(p==current->activeRoot){owned=true;break;}
  if(!owned)return -1;
  NativeImage* entry=nullptr;
  for(auto& item:current->images)if(item->object==obj){entry=item.get();break;}
  if(!pixels) {
    if(entry){
      lv_image_set_src(obj,nullptr);
      if(current->id=="music-assistant"&&current->activeWidget=="library"){
        lv_obj_remove_event_cb(obj,nativeImageDeleted);
        auto& images=current->images;
        for(auto it=images.begin();it!=images.end();++it)if(it->get()==entry){images.erase(it);break;}
      }else{lv_image_cache_drop(&entry->descriptor);heap_caps_free(entry->data);entry->data=nullptr;entry->descriptor={};}
    }
    return 0;
  }
  if(!width||!height||width>480||height>480||width*height>480u*320u)return -1;
  size_t length=static_cast<size_t>(width)*height*2;
  size_t allocated=0;
  for(const auto& item:current->images)if(item->data&&item.get()!=entry)allocated+=item->descriptor.data_size;
  if(allocated+length>512u*1024u)return -1;
  // Allocate before detaching the existing image so failure leaves it intact.
  auto* copy=static_cast<uint8_t*>(heap_caps_malloc(length,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!copy)return -1;
  memcpy(copy,pixels,length);
  if(!entry) {
    if(current->images.size()>=16){heap_caps_free(copy);return -1;}
    auto item=std::unique_ptr<NativeImage>(new(std::nothrow) NativeImage);
    if(!item){heap_caps_free(copy);return -1;}
    entry=item.get();entry->object=obj;current->images.push_back(std::move(item));
    lv_obj_add_event_cb(obj,nativeImageDeleted,LV_EVENT_DELETE,current);
  }
  lv_image_set_src(obj,nullptr);
  if(entry->data){lv_image_cache_drop(&entry->descriptor);heap_caps_free(entry->data);}
  entry->data=copy;entry->descriptor={};
  entry->descriptor.header.magic=LV_IMAGE_HEADER_MAGIC;
  entry->descriptor.header.cf=LV_COLOR_FORMAT_RGB565;
  entry->descriptor.header.w=width;entry->descriptor.header.h=height;entry->descriptor.header.stride=width*2;
  entry->descriptor.data_size=length;entry->descriptor.data=copy;
  lv_image_set_src(obj,&entry->descriptor);return 0;
}
int nativeJpegDecode(const void* jpeg,size_t length,uint32_t width,uint32_t height) {
  if(!current||!current->inCall||current->cameraJob||current->activeEvent==TACTULA_NATIVE_STOP||
     !jpeg||!length||length>512u*1024u||!width||!height||width>480||height>480||width*height>480u*320u)return -1;
  auto job=std::shared_ptr<NativeIo>(new(std::nothrow) NativeIo);
  if(!job)return -1;
  job->kind=NativeIo::Jpeg;job->width=width;job->height=height;
  // Keep large compressed input in PSRAM, rather than internal heap.
  auto* input=static_cast<uint8_t*>(heap_caps_malloc(length,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!input)return -1;
  memcpy(input,jpeg,length);job->jpegInput=input;job->jpegLength=length;
  auto* holder=new(std::nothrow) std::shared_ptr<NativeIo>(job);
  if(!holder)return -1;
  if(xTaskCreatePinnedToCore(nativeIoWorker,"native_jpeg",6144,holder,1,nullptr,0)!=pdPASS){delete holder;return -1;}
  current->cameraJob=job;return 0;
}
int nativeStreamOpen(const char* host,uint16_t port,const char* ca,uint32_t unverified) {
  if(!current||!current->inCall||current->stream||current->activeEvent==TACTULA_NATIVE_STOP||
     !validTlsOptions(host,port,ca,unverified)||streamWorkers.load()>=2)return -1;
  auto job=std::shared_ptr<NativeStream>(new(std::nothrow) NativeStream);
  if(!job)return -1;
  job->host=host;job->port=port;job->ca=ca?ca:"";job->unverified=unverified;
  job->rx=xStreamBufferCreate(8192,1);job->tx=xStreamBufferCreate(4096,1);
  if(!job->rx||!job->tx)return -1;
  auto* holder=new(std::nothrow) std::shared_ptr<NativeStream>(job);
  if(!holder)return -1;
  streamWorkers.fetch_add(1);
  if(xTaskCreatePinnedToCore(nativeStreamWorker,"native_stream",8192,holder,1,nullptr,0)!=pdPASS){streamWorkers.fetch_sub(1);delete holder;return -1;}
  current->stream=job;return 0;
}
NativeStream* getStream(){return current&&current->inCall?current->stream.get():nullptr;}
int nativeStreamStatus(){auto* job=getStream();return job?job->state.load():-1;}
int nativeStreamWrite(const void* bytes,size_t length) {
  auto* job=getStream();
  if(!job||job->state.load()!=1||!bytes||!length||length>4096)return -1;
  if(xStreamBufferSpacesAvailable(job->tx)<length)return 0;
  return xStreamBufferSend(job->tx,bytes,length,0)==length?1:-1;
}
int nativeStreamRead(void* bytes,size_t capacity,size_t* length) {
  auto* job=getStream();
  if(!job||!bytes||!capacity||!length)return -1;
  *length=xStreamBufferReceive(job->rx,bytes,capacity,0);
  return *length?1:job->state.load()<0?-1:0;
}
int nativeStreamClose(){auto* job=getStream();if(!job)return -1;job->stop.store(true);current->stream.reset();return 0;}
// A single host-owned drawing object, inspired by TouchDeck's drawn clock
// rendering (Rafał Stolarek, MIT). Commands are copied, never retain ELF pointers.
struct VectorCommand {
  int kind=0,x1=0,y1=0,x2=0,y2=0;
  uint32_t rgb=0,size=0,opa=0;
  char text[129]{};
  bool same(const VectorCommand& b)const{
    return kind==b.kind&&x1==b.x1&&y1==b.y1&&x2==b.x2&&y2==b.y2&&rgb==b.rgb&&size==b.size&&opa==b.opa&&!strcmp(text,b.text);
  }
};
struct VectorSurface {
  std::vector<VectorCommand> shown,pending;
  bool building=false;
};
void vectorDraw(lv_event_t* e){
  auto* data=static_cast<VectorSurface*>(lv_event_get_user_data(e));
  if(lv_event_get_code(e)==LV_EVENT_DELETE){delete data;return;}
  auto* layer=lv_event_get_layer(e);if(!layer||!data)return;
  lv_area_t pos;lv_obj_get_coords(lv_event_get_target_obj(e),&pos);
  for(const auto& c:data->shown){
    lv_area_t a={pos.x1+c.x1,pos.y1+c.y1,pos.x1+c.x2,pos.y1+c.y2};
    if(c.kind==1){
      lv_draw_line_dsc_t d;lv_draw_line_dsc_init(&d);
      d.p1.x=a.x1;d.p1.y=a.y1;d.p2.x=a.x2;d.p2.y=a.y2;
      d.color=lv_color_hex(c.rgb);d.width=c.size;d.opa=c.opa;d.round_start=1;d.round_end=1;
      lv_draw_line(layer,&d);
    }else if(c.kind==2){
      lv_draw_rect_dsc_t d;lv_draw_rect_dsc_init(&d);
      d.bg_color=lv_color_hex(c.rgb);d.bg_opa=c.opa;
      d.radius=std::min<int>(c.size,std::min(lv_area_get_width(&a),lv_area_get_height(&a))/2);
      lv_draw_rect(layer,&d,&a);
    }else{
      const auto* font=static_cast<const lv_font_t*>(deckui::nativeThemeFont(c.size));if(!font)continue;
      lv_draw_label_dsc_t d;lv_draw_label_dsc_init(&d);
      d.text=c.text;d.text_local=1;d.font=font;d.color=lv_color_hex(c.rgb);d.opa=c.opa;d.align=LV_TEXT_ALIGN_CENTER;
      lv_draw_label(layer,&d,&a);
    }
  }
}
void vectorDirty(lv_obj_t* obj,const VectorCommand& c){
  lv_area_t pos;lv_obj_get_coords(obj,&pos);
  int pad=c.kind==1?c.size+2:2;
  lv_area_t a={pos.x1+std::min(c.x1,c.x2)-pad,pos.y1+std::min(c.y1,c.y2)-pad,
               pos.x1+std::max(c.x1,c.x2)+pad,pos.y1+std::max(c.y1,c.y2)+pad};
  lv_obj_invalidate_area(obj,&a);
}
int vectorExchange(lv_obj_t* root,tactula_native_exchange& x,uint32_t op){
  if(!root)return -1;
  auto* obj=lv_obj_get_child(root,0);
  VectorSurface* data=nullptr;
  if(!obj&&op==TACTULA_X_DRAW_BEGIN){
    data=new(std::nothrow) VectorSurface();if(!data)return -1;
    obj=lv_obj_create(root);if(!obj){delete data;return -1;}
    lv_obj_remove_style_all(obj);lv_obj_remove_flag(obj,(lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_user_data(obj,data);
    lv_obj_add_event_cb(obj,vectorDraw,LV_EVENT_DRAW_MAIN,data);
    lv_obj_add_event_cb(obj,vectorDraw,LV_EVENT_DELETE,data);
  }else if(obj&&lv_obj_get_child_count(root)==1){
    // Verify callback identity before interpreting object user data.
    for(uint32_t i=0;i<lv_obj_get_event_count(obj);++i){
      auto* ev=lv_obj_get_event_dsc(obj,i);
      if(lv_event_dsc_get_cb(ev)==vectorDraw){data=static_cast<VectorSurface*>(lv_obj_get_user_data(obj));break;}
    }
  }
  if(!data)return -1;
  if(op==TACTULA_X_DRAW_BEGIN){
    lv_obj_set_layout(root,LV_LAYOUT_NONE);lv_obj_set_style_bg_opa(root,LV_OPA_TRANSP,0);
    lv_obj_set_size(obj,lv_pct(100),lv_pct(100));lv_obj_set_pos(obj,0,0);
    data->pending.clear();data->building=true;return 0;
  }
  if(!data->building)return -1;
  if(op==TACTULA_X_DRAW_ADD){
    if(data->pending.size()>=96||x.progress<0||x.progress>255)return -1;
    VectorCommand c{};
    c.kind=!strcmp(x.entity,"line")?1:!strcmp(x.entity,"rect")?2:!strcmp(x.entity,"text")?3:0;
    char tail;
    // Large P4 analogue dials legitimately need radii above 128 pixels.
    // Keep the original bounds for stroke widths and text sizes.
    if(x.height>(c.kind==2?2048u:128u))return -1;
    if(!c.kind||sscanf(x.secondary,"%d,%d,%d,%d%c",&c.x1,&c.y1,&c.x2,&c.y2,&tail)!=4)return -1;
    for(int n:{c.x1,c.y1,c.x2,c.y2})if(n < -4096||n>4096)return -1;
    if(c.kind!=1&&(c.x2<c.x1||c.y2<c.y1))return -1;
    c.rgb=x.width&0xffffff;c.size=x.height;c.opa=x.progress;
    if(c.kind==3)strlcpy(c.text,x.value,sizeof(c.text));
    data->pending.push_back(c);return 0;
  }
  data->building=false;
  const size_t count=std::max(data->shown.size(),data->pending.size());
  for(size_t i=0;i<count;++i){
    if(i<data->shown.size()&&i<data->pending.size()&&data->shown[i].same(data->pending[i]))continue;
    if(i<data->shown.size())vectorDirty(obj,data->shown[i]);
    if(i<data->pending.size())vectorDirty(obj,data->pending[i]);
  }
  data->shown.swap(data->pending);return 0;
}
int Instance::calendarRead(const String& entity,tactula_native_exchange& x) {
  const uint32_t generation=haCalendarGeneration();
  if(!calendar)calendar.reset(new(std::nothrow) CalendarCache);
  if(!calendar)return -1;
  if(calendar->generation!=generation){
    for(auto& slot:calendar->slots)slot=CalendarSlot{};
    calendar->generation=generation;
  }
  const uint32_t now=millis(),from=x.width,to=x.height;
  if(x.selection_index>=HA_CALENDAR_ROWS)return -1;
  CalendarSlot* slot=nullptr;
  // Consume finished workers, including ranges that are no longer visible.
  for(auto& item:calendar->slots){
    if(item.pending&&x.selection_index==0){
      const int state=item.pending->state.load(std::memory_order_acquire);
      if(state){
        if(state==1){item.ready=item.pending;item.updated=now;item.failed=false;}
        else item.failed=true;
        item.pending.reset();
      }
    }
    if(item.entity==entity&&item.from==from&&item.to==to)slot=&item;
  }
  if(haLink()!=HA_CONNECTED)return -1;
  if(!slot){
    if(!haCalendarRangeValid(from,to))return -1;
    for(auto& item:calendar->slots)if(!item.entity.length()){slot=&item;break;}
    if(!slot)for(auto& item:calendar->slots)if(!item.pending&&(!slot||now-item.used>now-slot->used))slot=&item;
    if(!slot)return 0;
    *slot=CalendarSlot{};slot->entity=entity;slot->from=from;slot->to=to;
  }
  slot->used=now;
  const bool refresh=!slot->ready||now-slot->updated>=300000;
  const bool retry=!slot->tried||now-slot->attempt>=60000;
  if(refresh&&retry&&!slot->pending&&!calendarWorkers.load()){
    slot->attempt=now;slot->tried=true;
    if(startNativeIo(slot->pending,NativeIo::Calendar,entity.c_str(),from,to))slot->failed=true;
  }
  if(!slot->ready)return slot->failed&&!slot->pending?-1:0;
  const auto* data=reinterpret_cast<const HaCalendarData*>(slot->ready->data);
  x.width=data->count;
  x.height=(slot->failed?TACTULA_CALENDAR_STALE:0u)|(data->incomplete?TACTULA_CALENDAR_INCOMPLETE:0u);
  if(x.selection_index>=data->count)return -2;
  const auto& row=data->rows[x.selection_index];
  strlcpy(x.title,row.start,sizeof(x.title));strlcpy(x.secondary_title,row.end,sizeof(x.secondary_title));
  strlcpy(x.value,row.summary,sizeof(x.value));strlcpy(x.secondary,row.location,sizeof(x.secondary));
  return 1;
}
int Instance::exchangeCall(uint32_t op) {
  if (!inCall || !exchange) return -1;
  auto& x=*exchange;
  if (!terminated(x.module)||!terminated(x.widget)||!terminated(x.title)||
      !terminated(x.icon)||!terminated(x.entity)||!terminated(x.value)||
      !terminated(x.secondary_title)||!terminated(x.secondary)||!terminated(x.unit)) return -1;
  if(op==TACTULA_X_DETAIL_OPEN){
    if((activeEvent!=TACTULA_NATIVE_RENDER&&activeEvent!=TACTULA_NATIVE_ACTION)||!activeRoot||detailRequest)return -1;
    const Surface* source=nullptr;
    for(const auto& s:surfaces)if(s.root==activeRoot){source=&s;break;}
    if(!source||!explicitDetailSource(*this,*source))return -1;
    for(size_t i=0;i<widgetCount;++i)if(widgets[i].key==x.widget&&widgets[i].persistentRender){
      if(activeEvent==TACTULA_NATIVE_ACTION)detailRequest=uint8_t(i+1);
      return 0;
    }
    return -1;
  }
  if(op==TACTULA_X_HA_MUSIC_REQUEST||op==TACTULA_X_HA_MUSIC_ROW||op==TACTULA_X_HA_MUSIC_PLAYER||
     op==TACTULA_X_HA_MUSIC_BROWSE||op==TACTULA_X_HA_MUSIC_THUMBNAIL){
    if(id!="music-assistant"||activeWidget!="library"||!settingIsEntity||settingIntegration!="media_player"||!activeRoot)return -4;
    const Surface* active=nullptr;
    for(const auto& surface:surfaces)if(surface.root==activeRoot){active=&surface;break;}
    if(!active)return -4;
    const String chosen=active->selection.length()?active->selection:moduleDefault(*this);
    const auto allowedPlayer=[&](const String& target){
      return target.length()&&target.length()<64&&target.startsWith("media_player.")&&validEntity(target.c_str())&&
        (!active->detail||target==active->selection)&&
        ((target==chosen&&target==moduleDefault(*this))||std::find(selections.begin(),selections.end(),target)!=selections.end());
    };
    if(op==TACTULA_X_HA_MUSIC_PLAYER){
      if(activeEvent!=TACTULA_NATIVE_RENDER&&activeEvent!=TACTULA_NATIVE_ACTION)return -1;
      String target=x.entity;
      if(!target.length()){
        if(x.selection_index>=16)return -1;
        unsigned index=x.selection_index;
        if(allowedPlayer(chosen)){
          if(!index)target=chosen;else --index;
        }
        if(!target.length())for(const auto& candidate:selections){
          if(candidate==chosen||!allowedPlayer(candidate))continue;
          if(!index){target=candidate;break;}--index;
        }
      }
      if(!allowedPlayer(target))return -1;
      strlcpy(x.entity,target.c_str(),sizeof(x.entity));
      HaEntity st;
      const bool known=haLink()==HA_CONNECTED&&haGetEntity(target,st)&&st.known;
      strlcpy(x.title,known&&st.name.length()?st.name.c_str():target.c_str(),sizeof(x.title));
      strlcpy(x.value,known&&st.state.length()?st.state.c_str():"unavailable",sizeof(x.value));
      return 0;
    }
    // A library surface may use any of this module's bounded configured
    // selections, but never an arbitrary unconfigured HA entity.
    if(!allowedPlayer(String(x.entity)))return -5;
    if(op==TACTULA_X_HA_MUSIC_BROWSE&&activeEvent==TACTULA_NATIVE_RENDER)return 0;
    if(op==TACTULA_X_HA_MUSIC_THUMBNAIL&&activeEvent==TACTULA_NATIVE_RENDER&&x.selection_index==UINT32_MAX)return 0;
    if(op==TACTULA_X_HA_MUSIC_REQUEST||op==TACTULA_X_HA_MUSIC_BROWSE){
      if(activeEvent!=TACTULA_NATIVE_ACTION||x.width>1000000||x.has_progress>1||x.progress<0||x.progress>1)return -1;
      if(musicWorkerActive.load(std::memory_order_acquire))return -2;
      if(haLink()!=HA_CONNECTED)return -6;
      if(op==TACTULA_X_HA_MUSIC_BROWSE){
        const char* prefix=!strcmp(x.widget,"browse_album")?"library://album/":!strcmp(x.widget,"browse_artist")?"library://artist/":nullptr;
        if(!prefix||x.has_progress||x.progress||strncmp(x.value,prefix,strlen(prefix))||!x.value[strlen(prefix)])return -1;
        for(const char* p=x.value+strlen(prefix);*p;++p)if(*p<'0'||*p>'9')return -1;
      }else if(strcmp(x.widget,"playlist")&&strcmp(x.widget,"album")&&strcmp(x.widget,"artist")&&
         strcmp(x.widget,"track")&&strcmp(x.widget,"radio")&&strcmp(x.widget,"queue")&&strcmp(x.widget,"search")&&strcmp(x.widget,"search_artist")&&strcmp(x.widget,"search_album")&&strcmp(x.widget,"search_track")&&strcmp(x.widget,"search_playlist")&&strcmp(x.widget,"search_radio"))return -1;
      // The PSRAM response is capped at 32 KiB. Leave room for the worker
      // stack, Wi-Fi, the live HA connection and other extensions.
      constexpr uint32_t internalCaps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
      constexpr uint32_t externalCaps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
      if(heap_caps_get_free_size(internalCaps)<64*1024||
         heap_caps_get_largest_free_block(internalCaps)<16*1024||
         heap_caps_get_free_size(externalCaps)<96*1024||
         heap_caps_get_largest_free_block(externalCaps)<32769){
        debugSerial.println("Native music: request refused (memory headroom)");
        return -3;
      }
      auto job=std::shared_ptr<MusicJob>(new(std::nothrow) MusicJob);
      if(!job)return -1;
      job->entity=x.entity;job->kind=x.widget;job->search=x.value;
      musicPageToken=musicPageToken==INT32_MAX?1:musicPageToken+1;job->token=musicPageToken;
      job->offset=x.width;job->favorites=x.has_progress==1;job->recent=x.progress==1;
      if(job->entity!=x.entity||job->kind!=x.widget||job->search!=x.value)return -1;
      auto* holder=new(std::nothrow) std::shared_ptr<MusicJob>(job);
      if(!holder)return -1;
      if(musicWorkerActive.exchange(true)){delete holder;return -2;}
      if(xTaskCreatePinnedToCore(musicWorker,"native_music",8192,holder,1,nullptr,0)!=pdPASS){
        musicWorkerActive.store(false);delete holder;return -1;
      }
      musicJob=job;return 0;
    }
    if(activeEvent!=TACTULA_NATIVE_RENDER||haLink()!=HA_CONNECTED||!musicJob||musicJob->entity!=x.entity)return -1;
    const int state=musicJob->state.load(std::memory_order_acquire);
    if(state<=0)return state;
    if(!musicJob->page||!haMusicPageCurrent(*musicJob->page))return -1;
    const auto& page=*musicJob->page;
    if(op==TACTULA_X_HA_MUSIC_THUMBNAIL){
      static int32_t loggedToken=0;
      static uint32_t loggedRows=0, attachedRows=0;
      if(loggedToken!=musicJob->token){loggedToken=musicJob->token;loggedRows=attachedRows=0;}
      const uint32_t bit=x.selection_index<12?1u<<x.selection_index:0;
      const bool first=bit&&!(loggedRows&bit);
      if(first){loggedRows|=bit;debugSerial.printf("Music art: row=%u token=%ld expected=%ld offset=%u expected_offset=%u\n",static_cast<unsigned>(x.selection_index),static_cast<long>(x.progress),static_cast<long>(musicJob->token),static_cast<unsigned>(x.width),page.offset);}
      if(x.progress!=musicJob->token||x.width!=page.offset||x.selection_index>=page.count)return -1;
      const auto& row=page.rows[x.selection_index];
      if(strcmp(x.value,row.uri)||!row.uri[0]||!row.image[0]){
        if(first)debugSerial.printf("Music art: row rejected uri_match=%d image_present=%d\n",strcmp(x.value,row.uri)==0,row.image[0]!=0);
        return -1;
      }
      // Fixed music-library row layout; verify every host-owned object.
      auto* list=lv_obj_get_child(activeRoot,3);
      auto* button=list?lv_obj_get_child(list,x.selection_index):nullptr;
      auto* image=button?lv_obj_get_child(button,4):nullptr;
      if(!image||!lv_obj_check_type(image,&lv_image_class)){
        if(first)debugSerial.println("Music art: image object missing or wrong type");
        return -1;
      }
      if(!lv_obj_is_visible(button))return 0;
      auto& thumb=musicJob->thumbnails[x.selection_index];
      if(thumb){
        int ready=thumb->state.load(std::memory_order_acquire);
        if(ready<=0)return ready;
        const bool attached=thumb->data&&nativeImageSet(image,reinterpret_cast<const uint16_t*>(thumb->data),40,40)==0;
        if(bit&&!(attachedRows&bit)){attachedRows|=bit;debugSerial.printf("Music art: row=%u attach=%s\n",static_cast<unsigned>(x.selection_index),attached?"ok":"failed");}
        return attached?1:-1;
      }
      if(musicThumbnailJob){
        if(!musicThumbnailJob->state.load(std::memory_order_acquire))return 0;
        musicThumbnailJob.reset();
      }
      if(musicWorkerActive.load(std::memory_order_acquire)||
         (cameraJob&&!cameraJob->state.load(std::memory_order_acquire))||
         (musicThumbnailStarted&&millis()-musicThumbnailStarted<350))return 0;
      constexpr uint32_t internalCaps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
      constexpr uint32_t externalCaps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
      if(heap_caps_get_free_size(internalCaps)<64*1024||heap_caps_get_largest_free_block(internalCaps)<16*1024||
         heap_caps_get_free_size(externalCaps)<192*1024||heap_caps_get_largest_free_block(externalCaps)<96*1024)return -1;
      if(startNativeIo(musicThumbnailJob,NativeIo::MusicArtwork,row.image,40,40))return -1;
      thumb=musicThumbnailJob;musicThumbnailStarted=millis();
      debugSerial.printf("Music art: row=%u worker started\n",static_cast<unsigned>(x.selection_index));
      return 0;
    }
    x.height=page.count;x.width=page.offset;x.progress=musicJob->token;
    if(x.selection_index>=page.count)return -2;
    const auto& row=page.rows[x.selection_index];
    strlcpy(x.value,row.uri,sizeof(x.value));strlcpy(x.secondary,row.name,sizeof(x.secondary));strlcpy(x.secondary_title,row.artist,sizeof(x.secondary_title));
    return 1;
  }
  if(op==TACTULA_X_WEATHER_ARTWORK){
    if(activeEvent!=TACTULA_NATIVE_RENDER||!activeRoot||settingIntegration!="weather"||
       x.selection_index>=lv_obj_get_child_count(activeRoot)||x.width>64)return -1;
    auto* label=lv_obj_get_child(activeRoot,x.selection_index);
    return deckui::nativeWeatherArtwork(label,x.icon,x.width,x.has_progress!=0,x.height?((x.height-1)&0xffffff):0xffffff)?0:-1;
  }
  if(op==TACTULA_X_BIND_ARC||op==TACTULA_X_ARC_DRAG){
    if(activeEvent!=TACTULA_NATIVE_RENDER||!activeRoot)return -1;
    for(auto& surface:surfaces)if(surface.root==activeRoot){
      if(op==TACTULA_X_ARC_DRAG){
        auto* control=x.selection_index==1?surface.secondDrag:surface.dragArc;
        if(!control)return -1;
        x.has_progress=surface.dragging&&surface.activeDrag==control?1:0;
        x.progress=lv_obj_check_type(control,&lv_slider_class)?lv_slider_get_value(control):lv_arc_get_value(control);return 0;
      }
      if((activePhase!=TACTULA_RENDER_CREATE&&activePhase!=TACTULA_RENDER_REPAINT)||
         (x.selection_index==1?surface.secondDrag:surface.dragArc)||x.selection_index>1||!x.height||x.height>UINT32_MAX-1000||x.width>=lv_obj_get_child_count(activeRoot))return -1;
      auto* arc=lv_obj_get_child(activeRoot,x.width);
      if(!arc||(!lv_obj_check_type(arc,&lv_arc_class)&&!lv_obj_check_type(arc,&lv_slider_class)))return -1;
      if(x.selection_index==1)surface.secondDrag=arc;else surface.dragArc=arc;
      if(lv_obj_check_type(arc,&lv_slider_class))lv_slider_set_range(arc,0,1000);else lv_arc_set_range(arc,0,1000);
      lv_obj_add_flag(arc,static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_PRESS_LOCK));
      lv_obj_remove_flag(arc,static_cast<lv_obj_flag_t>(LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_SCROLL_CHAIN|LV_OBJ_FLAG_GESTURE_BUBBLE));
      lv_obj_set_ext_click_area(arc,NATIVE_DRAG_HIT_PAD);
      auto* data=reinterpret_cast<void*>(static_cast<uintptr_t>(x.height));
      lv_obj_add_event_cb(arc,nativeArcEvent,LV_EVENT_PRESSED,data);
      lv_obj_add_event_cb(arc,nativeArcEvent,LV_EVENT_VALUE_CHANGED,data);
      lv_obj_add_event_cb(arc,nativeArcEvent,LV_EVENT_RELEASED,data);
      lv_obj_add_event_cb(arc,nativeArcEvent,LV_EVENT_PRESS_LOST,data);
      deckui::invalidateSwipeZones();return 0;
    }
    return -1;
  }
  if(op>=TACTULA_X_DRAW_BEGIN&&op<=TACTULA_X_DRAW_END){
    if(activeEvent!=TACTULA_NATIVE_RENDER)return -1;
    return vectorExchange(activeRoot,x,op);
  }
  if(op==TACTULA_X_TIME){
    timeval tv{};if(gettimeofday(&tv,nullptr)||tv.tv_sec<1577836800)return -1;
    time_t stamp=tv.tv_sec;tm parts{};
    if(!strcmp(x.entity,"local")){if(!localtime_r(&stamp,&parts))return -1;}
    else{
      if(strcmp(x.entity,"utc")){
        char* end=nullptr;long offset=strtol(x.entity,&end,10);
        if(end==x.entity||*end||offset < -720||offset > 840)return -1;
        stamp+=offset*60;
      }
      if(!gmtime_r(&stamp,&parts))return -1;
    }
    x.width=parts.tm_hour;x.height=parts.tm_min;x.progress=parts.tm_sec;
    x.has_progress=tv.tv_usec/1000;x.selection_index=parts.tm_wday;
    strftime(x.value,sizeof(x.value),"%Y-%m-%d",&parts);
    strftime(x.secondary,sizeof(x.secondary),"%H:%M:%S",&parts);
    strlcpy(x.unit,deckui::nativeTime24h()?"24":"12",sizeof(x.unit));return 0;
  }
  if(op==TACTULA_X_DEVICE_INFO){
    if(!strcmp(x.entity,"date_format")){
      const uint8_t date = netSettings.dateFormat;
      strlcpy(x.value,systemDateFormatName(date),sizeof(x.value));
      x.width=bool(date & 8);return 0;
    }
    if(!strcmp(x.entity,"display")){
      deckui::nativeDisplayDimensions(x.width,x.height);return 0;
    }
    if(!strcmp(x.entity,"capabilities")){
      x.width=TACTULA_CAP_HA|TACTULA_CAP_CAMERA|TACTULA_CAP_HTTP|
        TACTULA_CAP_MQTT|TACTULA_CAP_TLS|TACTULA_CAP_JPEG|
        TACTULA_CAP_WEB_PAGE|TACTULA_CAP_NOTIFICATION|TACTULA_CAP_TOGGLE|
        TACTULA_CAP_THEME|TACTULA_CAP_WIDGET_OPTIONS|TACTULA_CAP_TIME|TACTULA_CAP_VECTOR|TACTULA_CAP_CALENDAR|TACTULA_CAP_WIDGET_ENTITY_LIST|TACTULA_CAP_NOTIFICATION_SOUND|TACTULA_CAP_MQTT_COMMAND|TACTULA_CAP_NOTIFICATION_OUTPUT|TACTULA_CAP_GLOBAL_STATUS|TACTULA_CAP_VOICE_ORB|TACTULA_CAP_ASSIST_PAIRING|TACTULA_CAP_MQTT_STATE|TACTULA_CAP_NOTIFICATION_REPEAT;
#if !defined(BOARD_IS_JC8012P4A1C) || defined(BOARD_IS_WAVESHARE_7B)
      x.width|=TACTULA_CAP_LOCAL_SOUND_OUTPUT;
#endif
      if(heap_caps_get_total_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT))x.width|=TACTULA_CAP_PSRAM;
      return 0;
    }
    uint32_t caps=0;
    if(!strcmp(x.entity,"internal_ram"))caps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    else if(!strcmp(x.entity,"psram"))caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
    else return -1;
    x.width=heap_caps_get_free_size(caps);
    x.height=heap_caps_get_largest_free_block(caps);
    x.has_progress=heap_caps_get_total_size(caps);
    x.selection_index=heap_caps_get_minimum_free_size(caps);
    return 0;
  }
  if(op==TACTULA_X_TOGGLE_RENDER){
    if(activeEvent!=TACTULA_NATIVE_RENDER||!activeRoot||!x.title[0]||x.progress < -1||x.progress>1)return -1;
    if(strcmp(x.entity,"light")&&strcmp(x.entity,"switch"))return -1;
    const bool create=activePhase==TACTULA_RENDER_CREATE||activePhase==TACTULA_RENDER_REPAINT;
    if(!deckui::nativeToggleRender(activeRoot,lv_obj_get_width(activeRoot),lv_obj_get_height(activeRoot),x.title,x.entity,x.progress,create))return -1;
    if(create&&x.width&&bindNativeClick(activeRoot,x.width))return -1;
    return 0;
  }
  if(op==TACTULA_X_GLOBAL_STATUS){
    if(activeEvent==TACTULA_NATIVE_START){
      if(globalWidget.length())return -1;
      for(size_t i=0;i<widgetCount;++i)if(widgets[i].key==x.widget&&widgets[i].persistentRender){
        globalWidget=x.widget;return 0;
      }
      return -1;
    }
    if((activeEvent!=TACTULA_NATIVE_TICK&&activeEvent!=TACTULA_NATIVE_ACTION)||
       !globalWidget.length()||globalWidget!=x.widget||strlen(x.value)>24||x.width>99||
       (x.width&&!x.value[0]))return -1;
    globalCount=x.width;strlcpy(globalText,x.value,sizeof(globalText));return 0;
  }
  // The initial Assist Display candidate accidentally used Calendar's opcode 64.
  // Accept that legacy ELF only for this module; Calendar keeps its original opcode.
  if(op==TACTULA_X_VOICE_ORB||(op==TACTULA_X_HA_CALENDAR_EVENTS&&installedId=="assist-display")){
    if(installedId!="assist-display")return -1;
    if(activeEvent==TACTULA_NATIVE_START){voiceOrb.reset(new(std::nothrow) voice_orb::Remote);voiceOrbEnabled=bool(voiceOrb);return voiceOrbEnabled?0:-1;}
    if(activeEvent!=TACTULA_NATIVE_TICK||!voiceOrbEnabled||!terminated(x.widget)||!terminated(x.value))return -1;
    JsonObjectConst prefs=fieldValues["_"].as<JsonObjectConst>();
    if(!strcmp(prefs["orb_enabled"]|"1","0"))voiceOrb->clear();
    if(!strcmp(x.widget,"orb-status")){
      voiceOrb->expire(millis());x.width=voiceOrb->phase;x.height=orbPairStatus;return 0;
    }
    if((prefs["orb_satellite"]|"")[0]||!strcmp(prefs["orb_enabled"]|"1","0"))return -1;
    if(!strcmp(prefs["orb_captions"]|"0","0")&&
       (!strcmp(x.widget,"orb-heard")||!strcmp(x.widget,"orb-reply")))return -1;
    return voiceOrb->command(x.widget,x.value,millis())?0:-1;
  }
  if(op==TACTULA_X_MQTT_STATE){
    if(activeEvent==TACTULA_NATIVE_START){mqttStateEnabled=true;mqttStateInstance=esp_random()|1u;x.width=mqttStateInstance;return 0;}
    if(!mqttStateEnabled)return -1;
    const bool timerModule=installedId=="advanced-timers";
    if(timerModule&&activeEvent==TACTULA_NATIVE_ACTION&&!strcmp(x.widget,"mirror-action")){
      if(!mqttCommandsEnabled||millis()-timerMirrorsAt>=6500||strlen(x.value)>32||
         (mirrorRequestId&&millis()-mirrorRequestAt<1500))return -1;
      if(strcmp(x.secondary,"pause_id")&&strcmp(x.secondary,"resume_id")&&
         strcmp(x.secondary,"cancel_id")&&strcmp(x.secondary,"restart_id")&&
         strcmp(x.secondary,"add_seconds_id"))return -1;
      bool found=false;for(JsonObjectConst row:timerMirrors.as<JsonArray>())
        if(!strcmp(row["key"]|"",x.value)){found=true;break;}
      if(!found||(!strcmp(x.secondary,"add_seconds_id")?x.width!=60:x.width!=0))return -1;
      mirrorRequestKey=x.value;mirrorRequestAction=x.secondary;mirrorRequestNumber=x.width;
      if(!++mirrorRequestId)++mirrorRequestId;mirrorRequestAt=millis();return 0;
    }
    if(activeEvent!=TACTULA_NATIVE_TICK)return -1;
    if(timerModule&&!strcmp(x.widget,"mirror")){
      if(millis()-timerMirrorsAt>=6500)return 0;
      auto rows=timerMirrors.as<JsonArrayConst>();
      if(x.selection_index>=rows.size())return 0;
      auto row=rows[x.selection_index].as<JsonObjectConst>();
      strlcpy(x.title,row["key"]|"",sizeof(x.title));
      strlcpy(x.value,row["name"]|"",sizeof(x.value));
      strlcpy(x.secondary,row["state"]|"",sizeof(x.secondary));
      strlcpy(x.unit,row["scope"]|"local",sizeof(x.unit));
      x.width=row["value"].as<uint32_t>();
      if(!strcmp(x.secondary,"running")){const uint32_t elapsed=(millis()-timerMirrorsAt)/1000;x.width=x.width>elapsed?x.width-elapsed:0;}
      x.height=row["total"].as<uint32_t>();
      x.progress=row["original"].as<uint32_t>();return 1;
    }
    if(!strcmp(x.widget,"begin")){
      mqttStateDraft.clear();mqttStateDraft["version"]=1;mqttStateDraft["instance"]=mqttStateInstance;
      mqttStateDraft["enabled"]=x.width!=0&&mqttCommandsEnabled;
      if(timerModule&&(!strcmp(x.unit,"local")||!strcmp(x.unit,"room")||!strcmp(x.unit,"global"))){
        mqttStateDraft["default_scope"]=x.unit; mqttStateDraft["primary"]=!strcmp(x.secondary,"1");
        mqttStateDraft["mirrors"]=x.selection_index!=0;
        if(mirrorRequestId&&millis()-mirrorRequestAt<8000){
          auto request=mqttStateDraft["request"].to<JsonObject>();
          request["id"]=mirrorRequestId;request["key"]=mirrorRequestKey;
          request["action"]=mirrorRequestAction;request["number"]=mirrorRequestNumber;
        }
      }
      if(x.value[0]&&strlen(x.value)<=32&&slug(x.value)){
        mqttStateDraft["ack"]=x.value;mqttStateDraft["ack_ok"]=x.has_progress!=0;
        mqttStateDraft["ack_id"]=x.height;
      }
      mqttStateDraft["records"].to<JsonArray>();mqttStateBuilding=true;return 0;
    }
    if(!mqttStateBuilding)return -1;
    if(!strcmp(x.widget,"row")){
      auto rows=mqttStateDraft["records"].as<JsonArray>();
      if(rows.size()>=8||strlen(x.value)>48||!slug(x.secondary)||strlen(x.secondary)>24){
        mqttStateBuilding=false;return -1;
      }
      for(JsonObjectConst row:rows)if(row["id"].as<uint32_t>()==x.selection_index){
        mqttStateBuilding=false;return -1;
      }
      auto row=rows.add<JsonObject>();row["id"]=x.selection_index;
      row["name"]=x.value;row["state"]=x.secondary;row["value"]=x.width;row["total"]=x.height;row["original"]=x.progress;
      if(timerModule&&(!strcmp(x.unit,"local")||!strcmp(x.unit,"room")||!strcmp(x.unit,"global")))row["scope"]=x.unit;
      if(mqttStateDraft.overflowed()){mqttStateBuilding=false;return -1;}return 0;
    }
    if(!strcmp(x.widget,"commit")){
      mqttStateBuilding=false;
      if(mqttStateDraft.overflowed()||measureJson(mqttStateDraft)>4096)return -1;
      String next;const size_t length=measureJson(mqttStateDraft);
      if(serializeJson(mqttStateDraft,next)!=length||next.length()!=length)return -1;
      mqttState=std::move(next);mqttStateAt=millis();return 0;
    }
    mqttStateBuilding=false;return -1;
  }
  if(op==TACTULA_X_MQTT_COMMAND){
    if(activeEvent==TACTULA_NATIVE_START){mqttCommandsEnabled=true;return 0;}
    if(activeEvent!=TACTULA_NATIVE_TICK||!mqttCommandsEnabled)return -1;
    while(!mqttCommands.empty()){
      auto cmd=std::move(mqttCommands.front());mqttCommands.erase(mqttCommands.begin());
      if(millis()-cmd.received>=15000)continue;
      strlcpy(x.widget,cmd.action.c_str(),sizeof(x.widget));
      strlcpy(x.value,cmd.text.c_str(),sizeof(x.value));x.width=cmd.number;return 1;
    }
    return 0;
  }
  if(op==TACTULA_X_NOTIFICATION||op==TACTULA_X_NOTIFICATION_SOUND||op==TACTULA_X_NOTIFICATION_OUTPUT||op==TACTULA_X_NOTIFICATION_REPEAT){
    if(activeEvent!=TACTULA_NATIVE_TICK&&activeEvent!=TACTULA_NATIVE_ACTION)return -1;
    if(!slug(x.widget)||!x.title[0]||!x.value[0])return -1;
    String severity=x.entity;
    if(severity!="info"&&severity!="warning"&&severity!="error")return -1;
    JsonDocument doc;doc["id"]=id+"_"+x.widget;doc["title"]=x.title;doc["message"]=String(x.value)+(op==TACTULA_X_NOTIFICATION&&x.secondary[0]?String(" ")+x.secondary:"");doc["severity"]=severity;doc["persistent"]=x.has_progress!=0;
    if(op!=TACTULA_X_NOTIFICATION&&x.secondary[0]){
      for(const char* p=x.secondary;*p;++p)if(static_cast<unsigned char>(*p)<32)return -1;
      doc["sound"]=x.secondary;doc["chime"]=true;
    }
    const bool repeat=op==TACTULA_X_NOTIFICATION_REPEAT;
    if(repeat){
      if(!x.has_progress||x.width>600)return -1;
      doc["repeat_chime"]=true;doc["repeat_duration_ms"]=x.width*1000u;doc["tts"]=false;
    }
    if(op==TACTULA_X_NOTIFICATION_OUTPUT||(repeat&&x.unit[0])){
      const String output=x.unit;
      if(output!="local"&&output!="remote"&&output!="both"&&output!="silent")return -1;
      if(!terminated(x.selection))return -1;
      if(x.selection[0]&&(output=="remote"||output=="both")){
        if(!String(x.selection).startsWith("media_player.")||!validEntity(x.selection))return -1;
        doc["player"]=x.selection;
      }
      doc["sound_output"]=output;doc["chime"]=output!="silent";doc["tts"]=false;
    }
    String payload,error;serializeJson(doc,payload);
    return deckReceiveNotification(payload,error)?0:-1;
  }
  if(op==TACTULA_X_CONNECTION){
    if(activeEvent!=TACTULA_NATIVE_TICK||!terminated(x.selection)||!x.title[0]||!validConfig(x.selection)||connections.size()>=8)return -1;
    String state=x.entity;if(state!="connected"&&state!="pending"&&state!="error"&&state!="neutral")return -1;
    JsonObject o=connections.add<JsonObject>();o["title"]=x.title;o["state"]=state;o["value"]=x.value;o["detail"]=x.secondary;return 0;
  }
  if(op==TACTULA_X_WIDGET_OPTION){
    if(activeEvent!=TACTULA_NATIVE_START||widgetOptions.size()>=32||!slug(x.widget)||!slug(x.entity)||!x.title[0]||!x.secondary[0])return -1;
    bool registered=false;for(size_t i=0;i<widgetCount;++i)if(widgets[i].key==x.widget)registered=true;
    if(!registered)return -1;
    for(const auto& o:widgetOptions)if(o.widget==x.widget&&o.reserves(x.entity))return -1;
    widgetOptions.push_back({x.widget,x.entity,x.title,x.secondary,x.value});return 0;
  }
  if(op==TACTULA_X_WIDGET_ENTITY_LIST){
    if(activeEvent!=TACTULA_NATIVE_START||!settingIsEntity||!selectionLimit||
       widgetOptions.size()>=32||!slug(x.widget)||!slug(x.entity)||strlen(x.entity)>30||
       !x.title[0]||x.width<1||x.width>8)return -1;
    bool registered=false;for(size_t i=0;i<widgetCount;++i)if(widgets[i].key==x.widget)registered=true;
    if(!registered)return -1;
    const NativeOption list{x.widget,x.entity,x.title,settingIntegration,String(),static_cast<uint8_t>(x.width)};
    for(const auto& o:widgetOptions)if(o.widget==x.widget&&(o.entityLimit||list.reserves(o.key)))return -1;
    widgetOptions.push_back(list);return 0;
  }
  if(op==TACTULA_X_WIDGET_ENTITY_AT){
    if(activeEvent!=TACTULA_NATIVE_RENDER&&activeEvent!=TACTULA_NATIVE_ACTION)return -1;
    x.value[0]=0;
    for(const auto& o:widgetOptions)if(o.widget==activeWidget&&o.entityLimit&&o.key==x.entity){
      if(x.selection_index>=o.entityLimit)return -1;
      if(!activeOptions.length())return 0;
      if(!activeListParsed){
        activeListParsed=true;
        activeListValid=!deserializeJson(activeListOptions,activeOptions)&&activeListOptions.is<JsonObject>();
      }
      if(!activeListValid)return -1;
      const String key=o.key+String(x.selection_index);
      const char* candidate=activeListOptions[key].as<const char*>();
      if(!candidate||!*candidate)return 0;
      if(strlen(candidate)>=64||!validEntity(candidate)||!String(candidate).startsWith(o.values+"."))return -1;
      strlcpy(x.value,candidate,sizeof(x.value));return 0;
    }return -1;
  }
  if(op==TACTULA_X_WIDGET_OPTION_READ){
    if(activeEvent!=TACTULA_NATIVE_RENDER&&activeEvent!=TACTULA_NATIVE_ACTION)return -1;
    for(const auto& o:widgetOptions)if(o.widget==activeWidget&&!o.entityLimit&&o.key==x.entity){
      JsonDocument d;String value=o.initial;
      if(activeOptions.length()&&!deserializeJson(d,activeOptions)){
        String candidate=d[o.key]|"";
        if(o.values=="@color"){
          bool valid=candidate.length()==7&&candidate[0]=='#';
          for(size_t j=1;valid&&j<7;++j){char c=candidate[j];valid=(c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F');}
          if(valid||candidate=="auto")value=candidate;
        }else{
          int at=0;while(at<(int)o.values.length()){int end=o.values.indexOf('|',at);if(end<0)end=o.values.length();if(candidate==o.values.substring(at,end)){value=candidate;break;}at=end+1;}
        }
      }
      strlcpy(x.value,value.c_str(),sizeof(x.value));return 0;
    }return -1;
  }
  if(op==TACTULA_X_MENU){
    if(activeEvent!=TACTULA_NATIVE_START||!x.title[0])return -1;
    String section=x.entity;if(section!="deck"&&section!="configuration"&&section!="device"&&section!="homeassistant"&&section!="media")return -1;
    menuSection=section;menuTitle=x.title;return 0;
  }
  if(op==TACTULA_X_CARD){
    if(activeEvent!=TACTULA_NATIVE_START||!slug(x.widget)||!x.title[0]||cards.size()>=8)return -1;
    for(const auto& c:cards)if(c.key==x.widget)return -1;
    cards.push_back({x.widget,x.title,x.value});activeCard=x.widget;return 0;
  }
  if(op==TACTULA_X_LIVE){
    if(activeEvent!=TACTULA_NATIVE_WEB_STATUS||!slug(x.widget)||livePage.size()>=48)return -1;
    JsonObject o=livePage.add<JsonObject>();o["card"]=x.module;o["key"]=x.widget;o["label"]=x.title;o["value"]=x.value;
    o["kind"]=x.entity;o["detail"]=x.secondary;o["progress"]=x.progress;return 0;
  }
  if(op==TACTULA_X_WEB_ACTION){
    if(activeEvent!=TACTULA_NATIVE_WEB_ACTION)return -1;
    webActionDone=x.progress==1;return 0;
  }
  if(op==TACTULA_X_FIELD){
    if(activeEvent!=TACTULA_NATIVE_START||!slug(x.widget)||!x.title[0]||fields.size()>=(installedId=="advanced-timers"?18u:16u))return -1;
    for(const auto& f:fields)if(f.key==x.widget)return -1;
    NativeField f;f.key=x.widget;f.label=x.title;f.kind=x.entity;f.initial=x.value;f.options=x.secondary;
    f.minimum=x.width;f.maximum=x.height;f.perDevice=x.has_progress!=0;f.card=activeCard;
    if(f.kind=="ha_entity"&&(!slug(f.options.c_str())||f.options.indexOf('-')>=0))return -1;
    if(f.kind!="action"&&!validFieldValue(f,f.initial))return -1;
    fields.push_back(f);return 0;
  }
  if(op==TACTULA_X_FIELD_READ){
    if(!terminated(x.selection))return -1;
    for(const auto& f:fields)if(f.key==x.widget){
      String scope=f.perDevice?String(x.selection):String("_");
      if(f.perDevice&&!validFieldScope(*this,scope))return -1;
      const char* stored=fieldValues[scope][f.key].as<const char*>();
      strlcpy(x.value,stored?stored:f.initial.c_str(),sizeof(x.value));return 0;
    }return -1;
  }
  if(op==TACTULA_X_SETTING_ENTITY) {
    if(activeEvent!=TACTULA_NATIVE_START||!slug(x.entity)||!x.title[0]||
       x.width<1||x.width>MAX_ENTITIES||selectionLimit)return -1;
    // Domain is used in a Jinja attribute expression; hyphens are not valid HA domains.
    if(strchr(x.entity,'-'))return -1;
    settingLabel=x.title;settingIntegration=x.entity;selectionLimit=x.width;settingIsEntity=true;return 0;
  }
  if(op==TACTULA_X_ENTITY_POLICY){
    if(activeEvent!=TACTULA_NATIVE_START||!settingIsEntity||entityPolicy)return -1;
    if(x.entity[0]&&(!slug(x.entity)||strlen(x.entity)>=32))return -1;
    if(x.widget[0]){
      bool found=false;
      for(const auto& f:fields)if(f.key==x.widget&&f.kind=="ha_entity"&&!f.perDevice&&f.options==settingIntegration)found=true;
      if(!found)return -1;
    }
    defaultEntityField=x.widget;discoveryArray=x.entity;entityPolicy=true;return 0;
  }
  if(op==TACTULA_X_HA_ATTRIBUTE_REGISTER){
    if(activeEvent!=TACTULA_NATIVE_START||!settingIsEntity||!slug(x.widget)||strlen(x.widget)>=32||
       x.width>1||(x.entity[0]&&(!x.width||strlen(x.entity)>=32||!slug(x.entity))))return -1;
    for(const auto& p:attributes)if(p.attribute==x.widget&&p.member==x.entity&&p.array==(x.width!=0))return 0;
    if(attributes.size()>=4)return -1;
    const uint16_t limit=x.progress>0?uint16_t(std::min(512,int(x.progress))):128;
    attributes.push_back({String(x.widget),String(x.entity),x.width!=0,limit});return 0;
  }
  if(op==TACTULA_X_HA_ATTRIBUTE_READ||op==TACTULA_X_HA_ATTRIBUTE_READ_CHUNK){
    if(activeEvent!=TACTULA_NATIVE_RENDER||!activeRoot||x.width>1)return -1;
    const NativeAttribute* registered=nullptr;
    for(const auto& p:attributes)if(p.attribute==x.widget&&p.member==x.entity&&p.array==(x.width!=0)){registered=&p;break;}
    if(!registered)return -1;
    const Surface* active=nullptr;
    for(const auto& s:surfaces)if(s.root==activeRoot){active=&s;break;}
    if(!active||std::find(selections.begin(),selections.end(),active->selection)==selections.end())return -1;
    HaAttributeRequest request{};
    strlcpy(request.entity,active->selection.c_str(),sizeof(request.entity));
    strlcpy(request.attribute,x.widget,sizeof(request.attribute));strlcpy(request.member,x.entity,sizeof(request.member));
    request.array=x.width!=0;request.textLimit=registered->textLimit;
    unsigned count=0,total=0;
    const bool chunk=op==TACTULA_X_HA_ATTRIBUTE_READ_CHUNK;
    if(chunk&&x.progress<0)return -1;
    int rc=haReadAttribute(request,x.selection_index,x.value,sizeof(x.value),count,chunk?unsigned(x.progress):0,&total);x.height=count;
    if(chunk)x.progress=total;return rc;
  }
  if(op==TACTULA_X_DETAIL_CONTEXT){
    if((activeEvent!=TACTULA_NATIVE_RENDER&&activeEvent!=TACTULA_NATIVE_ACTION)||!activeRoot)return -1;
    for(const auto& surface:surfaces)if(surface.root==activeRoot&&surface.detail)return 0;
    return -1;
  }
  if(op==TACTULA_X_DETAIL_REGISTER){
    if(activeEvent!=TACTULA_NATIVE_START||!settingIsEntity)return -1;
    for(size_t i=0;i<widgetCount;++i)if(widgets[i].detail)return -1;
    for(size_t i=0;i<widgetCount;++i)if(widgets[i].key==x.widget&&widgets[i].persistentRender){
      if(x.value[0]){
        JsonDocument options;
        if(deserializeJson(options,x.value)||!options.is<JsonObject>())return -1;
        for(JsonPair p:options.as<JsonObject>())if(!p.value().is<const char*>())return -1;
      }
      widgets[i].detailOptions=x.value;widgets[i].detail=true;return 0;
    }
    return -1;
  }
  if(op==TACTULA_X_HA_NEWS_ENTRY){
    if(id!="news"||!settingIsEntity||settingIntegration!="sensor"||activeEvent!=TACTULA_NATIVE_RENDER||!activeRoot)return -1;
    const Surface* active=nullptr;
    for(const auto& surface:surfaces)if(surface.root==activeRoot){active=&surface;break;}
    if(!active||!active->selection.startsWith("sensor.")||!validEntity(active->selection.c_str())||
       std::find(selections.begin(),selections.end(),active->selection)==selections.end())return -1;
    HaNewsPoint point{};unsigned count=0;
    int rc=haNewsEntry(active->selection,x.selection_index,point,count);
    x.width=count;strlcpy(x.value,point.title,sizeof(x.value));
    strlcpy(x.secondary,point.summary,sizeof(x.secondary));
    strlcpy(x.secondary_title,point.published,sizeof(x.secondary_title));
    return rc;
  }
  if(op==TACTULA_X_HA_CALENDAR_EVENTS){
    if(!settingIsEntity||settingIntegration!="calendar"||activeEvent!=TACTULA_NATIVE_RENDER||!activeRoot)return -1;
    for(const auto& surface:surfaces)if(surface.root==activeRoot){
      if(!surface.selection.startsWith("calendar.")||!validEntity(surface.selection.c_str())||
         std::find(selections.begin(),selections.end(),surface.selection)==selections.end())return -1;
      return calendarRead(surface.selection,x);
    }
    return -1;
  }
  if(op==TACTULA_X_HA_WEATHER_FORECAST){
    // Forecast access is scoped to the actual host-owned surface, including detail
    // popups. Do not depend on scratch fields left by other exchange operations.
    if(!settingIsEntity||settingIntegration!="weather"||activeEvent!=TACTULA_NATIVE_RENDER||!activeRoot)return -3;
    const Surface* active=nullptr;
    for(const auto& surface:surfaces)if(surface.root==activeRoot){active=&surface;break;}
    if(!active||!validEntity(active->selection.c_str())||!active->selection.startsWith("weather."))return -4;
    if(!active->detail&&std::find(selections.begin(),selections.end(),active->selection)==selections.end())return -5;
    bool daily=!strcmp(x.widget,"daily");if(!daily&&strcmp(x.widget,"hourly"))return -6;
    if(haLink()!=HA_CONNECTED)return -7;
    String forecastEntity=active->selection;
    // A popup may use a different, explicitly saved forecast provider.
    if(active->detail){
      const char* configured=fieldValues["_"]["forecast_entity"].as<const char*>();
      if(configured&&*configured){
        String candidate=configured;
        if(candidate.length()<64&&candidate.startsWith("weather.")&&validEntity(candidate.c_str()))forecastEntity=candidate;
      }
    }
    HaForecastPoint point{};
    int rc=haWeatherForecast(forecastEntity,daily,x.selection_index,point);
    if(rc!=1)return rc;
    HaEntity st;
    haGetEntity(forecastEntity,st);
    strlcpy(x.title,point.datetime,sizeof(x.title));strlcpy(x.icon,point.condition,sizeof(x.icon));
    strlcpy(x.value,point.temperature,sizeof(x.value));strlcpy(x.secondary,point.low,sizeof(x.secondary));
    strlcpy(x.secondary_title,point.rain,sizeof(x.secondary_title));strlcpy(x.unit,st.weatherTempUnit.c_str(),sizeof(x.unit));
    return 1;
  }
  if(op==TACTULA_X_MEDIA_OUTPUT_AT||op==TACTULA_X_MEDIA_OUTPUT_SELECT) {
    if(id!="media-player"||settingIntegration!="media_player"||!activeRoot)return -1;
    for(auto& s:surfaces)if(s.root==activeRoot&&s.detail&&s.mediaOrigin.length()){
      if(x.selection_index>=s.mediaOutputs.size())return -1;
      const String& target=s.mediaOutputs[x.selection_index];
      if(op==TACTULA_X_MEDIA_OUTPUT_AT){
        if(activeEvent!=TACTULA_NATIVE_RENDER)return -1;
        HaEntity e;haGetEntity(target,e);
        strlcpy(x.value,target.c_str(),sizeof(x.value));
        strlcpy(x.title,e.name.length()?e.name.c_str():target.c_str(),sizeof(x.title));
        return 0;
      }
      if(activeEvent!=TACTULA_NATIVE_ACTION||
         (target!=s.mediaOrigin&&!deckui::nativeMediaOutputAllowed(target)))return -1;
      if(s.selection!=target){
        s.selection=target;s.haKnown=false;s.haVersion=0;s.lastFrame=millis()-1000;
        ++entityRevision;
      }
      return 0;
    }
    return -1;
  }
  if(op==TACTULA_X_HA_STATE||op==TACTULA_X_HA_MEDIA_ATTRIBUTE||op==TACTULA_X_HA_MEDIA_ARTWORK||op==TACTULA_X_HA_WEATHER_ATTRIBUTE) {
    bool detailAllowed=false;
    if(activeRoot)for(const auto& surface:surfaces)
      if(surface.root==activeRoot&&surface.detail&&surface.selection==x.entity){
        detailAllowed=true;break;
      }
    if(!settingIsEntity||(activeEvent!=TACTULA_NATIVE_RENDER&&activeEvent!=TACTULA_NATIVE_ACTION)||
       !validEntity(x.entity)||!terminated(x.selection)||strcmp(x.entity,x.selection)||
       (!detailAllowed&&std::find(selections.begin(),selections.end(),String(x.entity))==selections.end()))return -1;
    HaEntity st;
    if(haLink()!=HA_CONNECTED||!haGetEntity(x.entity,st)||!st.known||st.state=="unknown"||st.state=="unavailable")
      return op==TACTULA_X_HA_STATE&&haNativeStatePending(x.entity)?1:-1;
    if(op==TACTULA_X_HA_WEATHER_ATTRIBUTE){
      if(settingIntegration!="weather"||!terminated(x.widget))return -1;
      const String key=x.widget;
      float value=NAN;
      String unit;
      if(key=="temperature"){value=st.weatherTemp;unit=st.weatherTempUnit;}
      else if(key=="apparent_temperature"){value=st.weatherFeels;unit=st.weatherTempUnit;}
      else if(key=="humidity"){value=st.weatherHumidity;unit="%";}
      else if(key=="wind_speed"){value=st.weatherWind;unit=st.weatherWindUnit;}
      else if(key=="wind_gust_speed"){value=st.weatherGust;unit=st.weatherWindUnit;}
      else if(key=="pressure"){value=st.weatherPressure;unit=st.weatherPressureUnit;}
      else if(key=="visibility"){value=st.weatherVisibility;unit=st.weatherVisibilityUnit;}
      else if(key=="uv_index")value=st.weatherUV;
      else if(key=="dew_point"){value=st.weatherDew;unit=st.weatherTempUnit;}
      else if(key=="precipitation_probability"){value=st.weatherRainChance;unit="%";}
      else if(key=="wind_bearing"){value=st.weatherBearing;unit="\xC2\xB0";}
      else return -1;
      if(!isfinite(value)||unit.length()>=sizeof(x.unit))return -1;
      int n=snprintf(x.value,sizeof(x.value),"%.8g",(double)value);
      if(n<0||n>=(int)sizeof(x.value))return -1;
      strlcpy(x.unit,unit.c_str(),sizeof(x.unit));x.width=st.version;return 0;
    }
    if(op==TACTULA_X_HA_MEDIA_ARTWORK){
      if(settingIntegration!="media_player"||!st.mediaPicture.length()||!x.width||!x.height||x.width>320||x.height>320)return -1;
      return startNativeIo(cameraJob,NativeIo::Artwork,st.mediaPicture.c_str(),x.width,x.height);
    }
    if(op==TACTULA_X_HA_MEDIA_ATTRIBUTE){
      if(settingIntegration!="media_player"||!terminated(x.widget))return -1;
      const String key=x.widget;
      String value;
      if(key=="title")value=st.mediaTitle;
      else if(key=="artist")value=st.mediaArtist;
      else if(key=="album")value=st.mediaAlbum;
      else if(key=="app")value=st.mediaApp;
      else if(key=="source")value=st.mediaSource;
      else if(key=="picture")value=st.mediaPicture;
      else if(key=="device_class")value=st.deviceClass;
      else if(key=="picture_key"){
        // The full proxy URL stays in the host; the module needs only a cache identity.
        if(st.mediaPicture.length()){
          uint64_t hash=14695981039346656037ULL;
          for(size_t i=0;i<st.mediaPicture.length();++i){hash^=(uint8_t)st.mediaPicture[i];hash*=1099511628211ULL;}
          char keyText[24];snprintf(keyText,sizeof(keyText),"art:%016llx",(unsigned long long)hash);value=keyText;
        }
      }
      else if(key=="webos")value=String((int)st.mediaWebOsPlatform);
      else if(key=="source_at"){
        size_t start=0;
        for(uint32_t i=0;i<x.selection_index;++i){
          int next=st.mediaSources.indexOf('\n',start);
          if(next<0)return -1;
          start=next+1;
        }
        if(start>=st.mediaSources.length())return -1;
        int end=st.mediaSources.indexOf('\n',start);
        value=st.mediaSources.substring(start,end<0?st.mediaSources.length():size_t(end));
      }else if(key=="playback"){
        snprintf(x.secondary,sizeof(x.secondary),"%.8g,%.8g",(double)st.mediaPosition,(double)st.mediaDuration);
        snprintf(x.value,sizeof(x.value),"%d,%d,%d",(int)st.level,(int)st.mediaMute,(int)st.mediaShuffle);
        x.progress=st.mediaFeatures;x.width=st.version;
        x.height=st.mediaPositionAt?millis()-st.mediaPositionAt:0;
        strlcpy(x.title,st.mediaRepeat.c_str(),sizeof(x.title));
        return 0;
      }else return -1;
      if(value.length()>=sizeof(x.value))return -1;
      strlcpy(x.value,value.c_str(),sizeof(x.value));return 0;
    }
    if(st.state.length()>=sizeof(x.value))return -1;
    strlcpy(x.value,st.state.c_str(),sizeof(x.value));
    strlcpy(x.title,st.name.c_str(),sizeof(x.title));
    strlcpy(x.unit,st.unit.c_str(),sizeof(x.unit));
    x.width=st.version;x.secondary[0]=0;x.secondary_title[0]=0;x.icon[0]=0;
    if(settingIntegration=="climate"){
      // Same unit precedence as the built-in climate temperature headline.
      const char* tempUnit=st.weatherTempUnit.length()?st.weatherTempUnit.c_str():st.unit.length()?st.unit.c_str():"\xC2\xB0" "C";
      strlcpy(x.unit,tempUnit,sizeof(x.unit));
      int n=snprintf(x.secondary,sizeof(x.secondary),"%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g",
        (double)st.target,(double)st.current,(double)st.targetLow,(double)st.targetHigh,
        (double)st.tempMin,(double)st.tempMax,(double)st.tempStep);
      if(n<0||n>=(int)sizeof(x.secondary)||st.hvacModes.length()>=sizeof(x.icon))return -1;
      strlcpy(x.secondary_title,st.hvacAction.c_str(),sizeof(x.secondary_title));
      strlcpy(x.icon,st.hvacModes.c_str(),sizeof(x.icon));
    }
    return 0;
  }
  if(op==TACTULA_X_SETTING) {
    // Only a bounded HA integration device selector is currently supported.
    if(activeEvent!=TACTULA_NATIVE_START||!slug(x.entity)||!x.title[0]||x.width<1||x.width>4)return -1;
    settingLabel=x.title;settingIntegration=x.entity;selectionLimit=x.width;return 0;
  }
  if(op==TACTULA_X_SELECTION) {
    x.selection[0]=0;
    if(!selectionLimit||x.selection_index>=selections.size())return -1;
    strlcpy(x.selection,selections[x.selection_index].c_str(),sizeof(x.selection));return 0;
  }
  if(op==TACTULA_X_PUBLISH_SELECTED) {
    if(!terminated(x.selection)||!selectionLimit||x.progress < -1||x.progress>100)return -1;
    bool found=false;for(const auto& v:selections)if(v==x.selection){found=true;break;}
    if(!found)return -1;
    bool registered=false;for(size_t i=0;i<widgetCount;++i)if(widgets[i].key==x.widget){registered=true;break;}
    if(!registered)return -1;
    SelectedWidget* w=nullptr;
    for(auto& v:selectedValues)if(v.selection==x.selection&&v.key==x.widget){w=&v;break;}
    if(!w){if(selectedValues.size()>=selectionLimit*MAX_WIDGETS)return -1;selectedValues.push_back(SelectedWidget{});w=&selectedValues.back();w->selection=x.selection;w->key=x.widget;}
    if(w->value!=x.value||w->secondaryTitle!=x.secondary_title||w->secondary!=x.secondary||w->progress!=x.progress){
      w->value=x.value;w->secondaryTitle=x.secondary_title;w->secondary=x.secondary;w->progress=x.progress;++rev;
    }
    return 0;
  }
  if(op==TACTULA_X_RENDER_REGISTER || op==TACTULA_X_RENDER_PERSISTENT) {
    if(activeEvent!=TACTULA_NATIVE_START)return -1;
    for(size_t i=0;i<widgetCount;++i)if(widgets[i].key==x.widget){widgets[i].customRender=true;widgets[i].persistentRender=op==TACTULA_X_RENDER_PERSISTENT;return 0;}
    return -1;
  }
  if(op==TACTULA_X_RENDER_INTERVAL) {
    if(activeEvent!=TACTULA_NATIVE_START || (x.width && (x.width<50 || x.width>1000)))return -1;
    for(size_t i=0;i<widgetCount;++i)if(widgets[i].key==x.widget && widgets[i].persistentRender){widgets[i].frameMs=x.width;return 0;}
    return -1;
  }
  if(op==TACTULA_X_HA_SERVICE||op==TACTULA_X_HA_SERVICE_DEFERRED||op==TACTULA_X_HA_SERVICE_SUPERSEDE||op==TACTULA_X_HA_SERVICE_REFRESH) {
    if(activeEvent!=TACTULA_NATIVE_ACTION&&activeEvent!=TACTULA_NATIVE_WEB_ACTION)return -1;
    // Domain/service/target/data copied by host queue; no module callback.
    if(!slug(x.module)||!slug(x.widget)||!validEntity(x.entity))return -1;
    if(activeRoot)for(const auto& surface:surfaces)if(surface.root==activeRoot&&surface.detail){
      // Music Assistant's library calls a different HA domain from its entity.
      // Permit only its immediate play_media service, on the inherited player.
      const bool music=surface.explicitDetail&&id=="music-assistant"&&activeWidget=="library"&&
        settingIntegration=="media_player"&&op==TACTULA_X_HA_SERVICE&&
        !strcmp(x.module,"music_assistant")&&!strcmp(x.widget,"play_media");
      if(surface.selection!=x.entity||(!music&&settingIntegration!=x.module))return -1;
      if(surface.explicitDetail&&x.value[0]){
        JsonDocument data;
        if(deserializeJson(data,x.value)||!data.is<JsonObject>())return -1;
        for(JsonPair p:data.as<JsonObject>()){
          const char* k=p.key().c_str();
          if(!strcmp(k,"entity_id")||!strcmp(k,"device_id")||!strcmp(k,"area_id")||!strcmp(k,"target"))return -1;
        }
        if(music&&(data.size()!=3||!data["media_id"].is<const char*>()||
                   !data["media_type"].is<const char*>()||!data["enqueue"].is<const char*>()))return -1;
      }else if(music)return -1;
    }
    const bool refresh=op==TACTULA_X_HA_SERVICE_REFRESH;
    const bool deferred=op==TACTULA_X_HA_SERVICE_DEFERRED||(refresh&&x.width);
    if(deferred&&(activeEvent!=TACTULA_NATIVE_ACTION||!x.width||x.width>1000))return -1;
    const bool supersede=op==TACTULA_X_HA_SERVICE_SUPERSEDE||(refresh&&x.secondary[0]);
    if(supersede&&(activeEvent!=TACTULA_NATIVE_ACTION||!slug(x.secondary)))return -1;
    if(refresh&&(activeEvent!=TACTULA_NATIVE_ACTION||x.height<5000||x.height>30000||
                 !settingIsEntity||settingIntegration!=x.module||!terminated(x.selection)||
                 strcmp(x.entity,x.selection)))return -1;
    const bool queued=haCallNativeService(x.module,x.widget,x.entity,x.value,deferred?x.width:0,
                                          supersede?String(x.secondary):String(),refresh?x.height:0);
    if(!queued){
      debugSerial.printf("Native HA queue refused: %s.%s entity=%s\n",x.module,x.widget,x.entity);
    }
    return queued?0:-1;
  }
  if(op==TACTULA_X_RENDER_DONE) {
    if(activeEvent!=TACTULA_NATIVE_RENDER)return -1;
    renderDone=true;return 0;
  }
  if (op==TACTULA_X_REGISTER) {
    if (activeEvent!=TACTULA_NATIVE_START || !slug(x.module) || !slug(x.widget) ||
        !x.title[0] || (installedId!="legacy" && installedId!=x.module) || (id.length() && id!=x.module) || widgetCount>=MAX_WIDGETS ||
        x.width<1 || x.width>4 || x.height<1 || x.height>4) return -1;
    for (size_t i=0;i<widgetCount;++i) if (widgets[i].key==x.widget) return -1;
    id=x.module; auto& w=widgets[widgetCount++]; w.key=x.widget; w.title=x.title; w.icon=x.icon;
    w.width=x.width; w.height=x.height; w.hasProgress=x.has_progress!=0; ++rev; return 0;
  }
  if (op==TACTULA_X_SUBSCRIBE) {
    if (activeEvent!=TACTULA_NATIVE_START || !validEntity(x.entity)) return -1;
    for (const auto& e:entities) if (e==x.entity) return 0;
    if (entities.size()>=MAX_ENTITIES) return -1;
    entities.push_back(x.entity); ++entityRevision; return 0;
  }
  if (op==TACTULA_X_READ) {
    x.value[0]=0; x.unit[0]=0;
    bool found=false; for (const auto& e:entities) if(e==x.entity) {found=true;break;}
    if (!found || haLink()!=HA_CONNECTED) return -1;
    HaEntity st;
    if (!haGetEntity(x.entity,st) || !st.known || st.state=="unknown" || st.state=="unavailable") return -1;
    if (st.state.length()>=sizeof(x.value) || st.unit.length()>=sizeof(x.unit)) return -1;
    strlcpy(x.value,st.state.c_str(),sizeof(x.value)); strlcpy(x.unit,st.unit.c_str(),sizeof(x.unit)); return 0;
  }
  if (op==TACTULA_X_PUBLISH) {
    if (x.progress < -1 || x.progress > 100) return -1;
    for (size_t i=0;i<widgetCount;++i) if (widgets[i].key==x.widget) {
      auto& w=widgets[i];
      if (w.value!=x.value || w.secondaryTitle!=x.secondary_title || w.secondary!=x.secondary || w.progress!=x.progress) {
        w.value=x.value; w.secondaryTitle=x.secondary_title; w.secondary=x.secondary; w.progress=x.progress; ++rev;
      }
      return 0;
    }
  }
  return -1;
}
int Instance::invoke(uint32_t event,const char* widget,const char* selection,lv_obj_t* root,int width,int height,uint32_t phase,uint32_t action,const String& options) {
  tactula_native_exchange x{};
  strlcpy(x.config,config.c_str(),sizeof(x.config)); x.progress=-1;
  if(widget)strlcpy(x.widget,widget,sizeof(x.widget));
  if(selection)strlcpy(x.selection,selection,sizeof(x.selection));
  detailRequest=0;
  exchange=&x; activeEvent=event;activeOptions=options;activeWidget=widget?widget:"";
  tactula_native_api api={TACTULA_NATIVE_ABI,sizeof(tactula_native_api),event,registerCallback,readCallback,publishCallback,&x,exchangeCallback,root,static_cast<uint32_t>(width),static_cast<uint32_t>(height),phase,action,bindNativeClick,cameraRequest,cameraPoll,nativeHttpGet,nativeHttpPoll,nativeMqttOpen,nativeMqttStatus,nativeMqttSubscribe,nativeMqttPublish,nativeMqttPoll,nativeMqttClose,nativeTlsExchange,nativeTlsPoll,nativeImageSet,nativeJpegDecode,nativeStreamOpen,nativeStreamStatus,nativeStreamWrite,nativeStreamRead,nativeStreamClose,deckui::nativeThemeGet,deckui::nativeThemeColour,deckui::nativeThemeFont,deckui::nativeThemeIcon,nativeWakeModelRead,nativeWakeListen,nativeWakeFrame,nativeWakeDetected,nativeWakePreference,nativeWakeSetEnabled,nativeWakeValidationResult,nativeWakeWorkerRegister,nativeSessionRegister,nativeVoiceSettingsRegister};
  char* args[]={reinterpret_cast<char*>(&api),nullptr};
  activeRoot=root;activePhase=phase;
  current=this; nativeRuntimeSelect(&runtime); nativeHaSelect(ha); inCall=true;
  if(event==TACTULA_NATIVE_TICK) {
    connections.clear();connections.to<JsonArray>();
    if(selectionLimit) {
      std::vector<String> next;deckModuleSelections(id,moduleDefault(*this),next,inheritsDefault(*this));
      if(settingIsEntity){
        const String prefix=settingIntegration+".";
        next.erase(std::remove_if(next.begin(),next.end(),[&](const String& v){return !validEntity(v.c_str())||!v.startsWith(prefix)||v.length()>=64;}),next.end());
      }
      if(settingIntegration=="weather"){
        const char* provider=fieldValues["_"]["forecast_entity"].as<const char*>();
        if(provider&&*provider&&strlen(provider)<64&&validEntity(provider)&&String(provider).startsWith("weather.")&&std::find(next.begin(),next.end(),String(provider))==next.end())next.insert(next.begin(),String(provider));
      }
      if(next.size()>selectionLimit)next.resize(selectionLimit);
      if(next!=selections){
        selections.swap(next);selectedValues.clear();++rev;if(settingIsEntity)++entityRevision;
        if(calendar)for(auto& item:calendar->slots)
          if(std::find(selections.begin(),selections.end(),item.entity)==selections.end())item=CalendarSlot{};
      }
    }
    nativeHaPump(ha);
  }
  int result=esp_elf_request(&elf,0,1,args);
  if(activeListParsed){activeListOptions.clear();activeListParsed=activeListValid=false;}
  activeRoot=nullptr;activePhase=0;activeOptions="";activeWidget="";
  inCall=false; exchange=nullptr; activeEvent=0; current=nullptr; nativeHaSelect(nullptr); nativeRuntimeSelect(nullptr); ++calls;
  return result;
}
// Only the host attaches LVGL callbacks. The root's delete event also
// covers page rebuilds, so the loader never keeps a stale tile pointer.
void surfaceDeleted(lv_event_t* event) {
  auto* owner=static_cast<Instance*>(lv_event_get_user_data(event));
  auto* root=static_cast<lv_obj_t*>(lv_event_get_target(event));
  auto& surfaces=owner->surfaces;
  deckui::invalidateSwipeZones();
  for(const auto& s:surfaces)if(s.root==root&&s.detail){++entityRevision;break;}
  surfaces.erase(std::remove_if(surfaces.begin(),surfaces.end(),
    [root](const Instance::Surface& s){return s.root==root;}),surfaces.end());
}
void Instance::clearSurfaces() {
  while(!surfaces.empty()) {
    auto* root=surfaces.back().root;
    surfaces.pop_back();
    lv_obj_delete(root);
  }
}
bool Instance::render(const String& key,const String& selection,bool selected,lv_obj_t* tile,int width,int height,const String& options,bool detail,bool explicitDetail) {
  if(!running||inCall||!tile||width<=0||height<=0)return false;
  for(size_t i=0;i<widgetCount;++i) {
    const auto& w=widgets[i];
    if(!w.customRender||key!=String("module:")+id+":"+w.key)continue;
    const String chosen=moduleSelection(*this,selection,selected);
    Surface* existing=nullptr;
    for(auto& surface:surfaces)if(surface.tile==tile){existing=&surface;break;}
    lv_obj_t* root=existing?existing->root:nullptr;
    uint32_t phase=TACTULA_RENDER_REPAINT;
    if(w.persistentRender) {
      phase=(!existing||existing->key!=key||existing->selection!=chosen||existing->options!=options)?TACTULA_RENDER_CREATE:
        (existing->width!=width||existing->height!=height)?TACTULA_RENDER_RESIZE:TACTULA_RENDER_UPDATE;
    }
    if(!root) {
      root=lv_obj_create(tile);
      if(!root)return false;
      lv_obj_remove_style_all(root);
      lv_obj_remove_flag(root,LV_OBJ_FLAG_SCROLLABLE);
      lv_obj_remove_flag(root,LV_OBJ_FLAG_CLICKABLE);
      surfaces.push_back({tile,root,key,chosen,width,height});
      existing=&surfaces.back();
      lv_obj_add_event_cb(root,surfaceDeleted,LV_EVENT_DELETE,this);
    }
    // Keep objects alive for persistent updates and resize, but reset on a
    // changed selection or widget identity. The host still owns the subtree.
    if(phase==TACTULA_RENDER_REPAINT||phase==TACTULA_RENDER_CREATE){existing->pendingAction=0;existing->dragArc=nullptr;existing->secondDrag=nullptr;existing->activeDrag=nullptr;existing->dragging=existing->dragChanged=false;deckui::invalidateSwipeZones();lv_obj_clean(root);}
    if((detail||existing->detail)&&(detail!=existing->detail||existing->selection!=chosen))++entityRevision;
    existing->inheritsMediaDefault=!detail&&inheritsDefault(*this)&&(!selected||!selection.length());
    existing->detail=detail;existing->explicitDetail=explicitDetail;existing->key=key;existing->selection=chosen;existing->options=options;existing->width=width;existing->height=height;existing->lastFrame=millis();
    existing->haVersion=0;existing->haKnown=false;
    if(settingIsEntity&&chosen.length())existing->haKnown=haEntityRevision(chosen,existing->haVersion);
    lv_obj_set_size(root,width,height);
    lv_obj_align(root,LV_ALIGN_TOP_LEFT,0,0);
    renderDone=false;
    if(invoke(TACTULA_NATIVE_RENDER,w.key.c_str(),chosen.c_str(),root,width,height,phase,0,options)||!renderDone) {
      lv_obj_delete(root);return false;
    }
    deckui::invalidateSwipeZones();
    return true;
  }
  return false;
}
void Instance::resetView() {
  id="";title="";icon="";entity="";value="";
  for (auto& w:widgets) w=NativeWidget{};
  widgetCount=0; entities.clear(); ++entityRevision; ++rev;
}
bool Instance::view(const String& key,ModuleWidgetView& view,const String& selection,bool selected) {
  if (!running) return false;
  for (size_t i=0;i<widgetCount;++i) {
    const auto& w=widgets[i];
    if (key!=String("module:")+id+":"+w.key) continue;
    view=ModuleWidgetView{}; view.title=w.title; view.shortTitle=w.title; view.icon=w.icon;
    view.value=w.value.length()?w.value:String("--"); view.secondaryTitle=w.secondaryTitle;
    view.secondaryValue=w.secondary; view.progress=w.hasProgress; view.progressValue=w.progress;
    if(selectionLimit) {
      const String chosen=moduleSelection(*this,selection,selected);
      view.value=chosen.length()?"Connecting...":(id=="media-player"?"No default player":"Select device");view.secondaryTitle="";view.secondaryValue="";view.progressValue=-1;
      if(chosen.length()&&std::find(selections.begin(),selections.end(),chosen)==selections.end())view.value="Waiting / device limit";
      for(const auto& v:selectedValues)if(v.selection==chosen&&v.key==w.key){view.value=v.value;view.secondaryTitle=v.secondaryTitle;view.secondaryValue=v.secondary;view.progressValue=v.progress;break;}
    }
    return true;
  }
  if (key!=String("module:")+id+":text" || widgetCount) return false;
  view=ModuleWidgetView{}; view.title=title; view.shortTitle="Clock"; view.icon=icon;
  view.value=value.length()?value:String("--"); return true;
}
void Instance::appendWidgets(JsonArray registry) {
  if (!running) return;
  if (widgetCount) {
    for (size_t i=0;i<widgetCount;++i) {
      const auto& item=widgets[i];
      JsonObject w=registry.add<JsonObject>(); w["id"]=String("module:")+id+":"+item.key;
      w["module_id"]=id; if(menuSection=="homeassistant")w["category"]="Home Assistant"; else if(menuSection=="media")w["category"]="Media"; else if(menuTitle.length())w["category"]=menuTitle; w["name"]=item.title; w["icon"]=item.icon; w["version"]="0.1.0";
      w["default_width"]=item.width; w["default_height"]=item.height; w["kind"]="native";
      w["entity"]="Native module"; w["resizable"]=true;
      bool hasEntityList=false;
      JsonArray opts=w["options"].to<JsonArray>();
      for(const auto& o:widgetOptions)if(o.widget==item.key){
        if(o.entityLimit){
          JsonObject list=w["entity_list"].to<JsonObject>();
          list["key"]=o.key;list["label"]=o.label;list["domain"]=o.values;list["limit"]=o.entityLimit;
          hasEntityList=true;
        }else{
          JsonObject f=opts.add<JsonObject>();f["key"]=o.key;f["label"]=o.label;f["values"]=o.values;f["default"]=o.initial;
        }
      }
      if(selectionLimit&&!hasEntityList){JsonObject setting=w["setting"].to<JsonObject>();setting["kind"]=settingIsEntity?"ha_entity":"ha_device";setting["label"]=settingLabel;setting["default"]=moduleDefault(*this);setting["inherits_default"]=inheritsDefault(*this);setting["limit"]=selectionLimit;}
    }
    return;
  }
  JsonObject w=registry.add<JsonObject>();
  w["id"]=String("module:")+id+":text"; w["module_id"]=id; if(menuSection=="homeassistant")w["category"]="Home Assistant"; else if(menuSection=="media")w["category"]="Media"; else if(menuTitle.length())w["category"]=menuTitle; w["name"]=title;
  w["icon"]=icon; w["version"]="0.1.0"; w["default_width"]=2; w["default_height"]=1;
  w["kind"]="native"; w["entity"]=entity; w["resizable"]=true;
}
void Instance::status(JsonObject d) {
  d["running"]=running; d["config"]=config;
  if(id=="media-player")d["effective_default"]=widgetDefault(id,config);
  d["id"]=id; d["entity"]=entity; d["value"]=value; d["calls"]=calls;
  d["runtime_destructors"]=runtime.count;
  if(voiceProcess){d["voice_worker"]=voiceTask!=nullptr&&!voiceExited.load();d["voice_worker_frames"]=voiceFrames.load();d["voice_worker_stack_free"]=voiceStackFree.load();d["voice_worker_fault"]=voiceFault.load();}
  if(selectionLimit){d["widget_settings"]=true;JsonArray configured=d["selections"].to<JsonArray>();for(const auto& v:selections)configured.add(v);
    JsonArray values=d["selected_widgets"].to<JsonArray>();for(const auto& v:selectedValues){JsonObject o=values.add<JsonObject>();o["selection"]=v.selection;o["id"]=v.key;o["value"]=v.value;}}

  // Existing ELF widget registration already carries a developer-selected icon.
  // Use the first declared MDI widget icon for manual installs; no module ID map.
  for(size_t i=0;i<widgetCount;++i)if(widgets[i].icon.startsWith("mdi:")){
    d["icon"]=widgets[i].icon;break;
  }
  if(!d["icon"].is<const char*>()&&icon.startsWith("mdi:"))d["icon"]=icon;
  d["widget_count"]=widgetCount?widgetCount:(running?1:0);
  JsonArray list=d["subscriptions"].to<JsonArray>();
  if (entity.length()) list.add(entity);
  for (const auto& e:entities) list.add(e);
  JsonArray views=d["widgets"].to<JsonArray>();
  for (size_t i=0;i<widgetCount;++i) {
    const auto& w=widgets[i]; JsonObject v=views.add<JsonObject>();
    v["id"]=w.key; v["value"]=w.value; v["secondary"]=w.secondary; v["progress"]=w.progress;
  }
}


// Explicit lifecycle checkpoints only: never scan the heap on render/tick.
// A damaged heap is not safe to continue using. Panic recovery suppresses
// autostart, and the preceding log identifies the earliest failed check.
void nativeHeapCheckpoint(const char* stage,const String& id) {
  if(heap_caps_check_integrity(MALLOC_CAP_SPIRAM,true))return;
  debugSerial.printf("Native heap corruption: %s module=%s\n",stage,id.c_str());
  abort();
}
void unload(Instance* m) {
  nativeHeapCheckpoint("before unload",m->installedId);
  m->clearSurfaces();
  nativeHeapCheckpoint("after clear surfaces",m->installedId);
  if(m->sessionRun)agentModuleSessionUnregister(m);
  if(m->running) m->invoke(TACTULA_NATIVE_STOP);
  if(m->settingsControl)agentModuleSettingsUnregister(m);
  stopVoiceWorker(*m);
  if(m->voiceRegistered)agentModulePresent(false);
  nativeHeapCheckpoint("after stop callback",m->installedId);
  for(auto& session:m->mqttSessions)if(session){session->stop.store(true);session.reset();}
  m->tlsJob.reset();
  if(m->id=="music-assistant"){musicJob.reset();if(musicThumbnailJob&&musicThumbnailJob->state.load(std::memory_order_acquire))musicThumbnailJob.reset();}
  if(m->stream){m->stream->stop.store(true);m->stream.reset();}
  m->images.clear();
  // Keep image resident until both C++ destructors and ELF finalizers return.
  nativeHaDestroy(m->ha);m->ha=nullptr;
  if(m->sessionRuntime)nativeRuntimeFinalize(*m->sessionRuntime);
  if(m->voiceRuntime)nativeRuntimeFinalize(*m->voiceRuntime);
  nativeRuntimeFinalize(m->runtime);
  nativeHeapCheckpoint("before ELF deinit",m->installedId);
  esp_elf_deinit(&m->elf);
  nativeHeapCheckpoint("after ELF deinit",m->installedId);
  nativeRuntimeSelect(nullptr);
  delete m; ++entityRevision; ++rev; ++menuRevision;
}
}
// Fixed little-endian footer, outside the ELF section table. Read without
// relocating or executing untrusted code. Legacy uploads may supply an ID.
static bool uploadIdentity(String& id,const String& requested,String& error) {
  File f=LittleFS.open("/native-module.tmp","r");
  #if defined(BOARD_IS_JC8012P4A1C)
  constexpr uint8_t machine=243;
  constexpr const char* archTag="P4LE";
  #else
  constexpr uint8_t machine=94;
  constexpr const char* archTag="S3LE";
  #endif
  uint8_t h[52]{};
  if(!f||f.size()<sizeof(h)||f.size()>NATIVE_MAX_ELF_BYTES||f.read(h,sizeof(h))!=sizeof(h)||
     h[0]!=0x7f||h[1]!='E'||h[2]!='L'||h[3]!='F'||h[4]!=1||h[5]!=1||h[16]!=3||h[17]!=0||h[18]!=machine||h[19]!=0) {
    error="Invalid or incompatible ELF";return false;
  }
  uint8_t footer[48]{};
  bool tagged=f.size()>=sizeof(h)+sizeof(footer)&&f.seek(f.size()-sizeof(footer))&&
    f.read(footer,sizeof(footer))==sizeof(footer)&&memcmp(footer,"TACTMOD1",8)==0;
  if(tagged) {
    if(footer[39]!=0||footer[40]!=TACTULA_NATIVE_ABI||footer[41]||footer[42]||footer[43]||
       memcmp(footer+44,archTag,4)) {error="Unsupported module metadata / architecture";return false;}
    id=String(reinterpret_cast<const char*>(footer+8));
    if(requested.length()&&requested!=id){error="Module ID does not match embedded identity";return false;}
  } else {
    id=requested;
    if(!id.length()){error="Module has no embedded ID; enter its legacy ID";return false;}
  }
  if(!validId(id)||id=="legacy"){error="Invalid module ID";return false;}
  return true;
}
bool nativeCanInstall(const String& id,String& error) {
  if(!deckFsReady()){error="Storage unavailable";return false;}
  if(!validId(id)){error="Invalid module ID";return false;}
  if(LittleFS.exists(pathFor(id)))return true;
  if(LittleFS.exists(DIR)){
    File dir=LittleFS.open(DIR,"r");if(!dir||!dir.isDirectory()){error="Cannot read installed modules";return false;}
    dir.close();
  }
  if(!nativeInstallSlotAvailable(false,installedIds().size())){
    error=String("Installed module limit reached (")+String(NATIVE_MODULE_CAPACITY)+")";return false;
  }
  return true;
}
bool nativeInstall(const String& requested,String& error,String* message) {
  if(!deckFsReady()){error="Storage unavailable";return false;}
  String id;
  if(!uploadIdentity(id,requested,error))return false;
#if !defined(BOARD_IS_WAVESHARE_7B)
  if(id=="voice-assist"){error="Voice Assist requires Waveshare 7B";return false;}
#endif
  if(extensionManaged(id)&&!extensionTransitioning()){error="Use Extensions Manager for signed releases";return false;}
  if(!nativeCanInstall(id,error))return false;
  ++storageRevision; // Include partial/failed replacement transactions.
  const String path=pathFor(id),backup=path+".rollback";
  bool exists=LittleFS.exists(path);
  if(!LittleFS.exists(DIR)&&!LittleFS.mkdir(DIR)){error="Cannot create module directory";return false;}
  if(LittleFS.exists(backup)){error="Previous replacement is pending recovery; restart device first";return false;}
  auto* old=find(id);
  const bool wasRunning=old!=nullptr;
  const Settings saved=readSettings(id);
  const String runningConfig=old?old->config:saved.config;
  if(wasRunning&&!nativeStop(id,error))return false;
  if(exists&&!LittleFS.rename(path,backup)){
    error="Cannot back up installed module";
    if(wasRunning){String why;if(!nativeStart(why,runningConfig,id))error+="; previous restart failed: "+why;}
    return false;
  }
  auto rollback=[&](const String& reason){
    error=reason;
    if(LittleFS.exists(path)&&!LittleFS.remove(path)){error+="; cannot remove replacement";return false;}
    if(exists&&!LittleFS.rename(backup,path)){error+="; backup retained for recovery";return false;}
    if(wasRunning){String why;if(!nativeStart(why,runningConfig,id))error+="; previous restart failed: "+why;else error+="; previous module restored";}
    return false;
  };
  if(!LittleFS.rename("/native-module.tmp",path))return rollback("Cannot install ELF");
  if(wasRunning){
    String why;
    if(!nativeStart(why,runningConfig,id))return rollback("Replacement failed: "+why);
  }
  // Preserve saved configuration and autostart for replacements; fresh
  // installs remain stopped and have no implicit autostart permission.
  if(exists&&!LittleFS.remove(backup)) {
    if(wasRunning){String why;nativeStop(id,why);}
    return rollback("Cannot commit replacement");
  }
  if(std::find(bootInstalled.begin(),bootInstalled.end(),id)==bootInstalled.end())bootInstalled.push_back(id);
  setStartError(id,"");
  if(message)*message=exists?(wasRunning?"Module "+id+" updated and restarted":"Module "+id+" updated; remains stopped"):"Module "+id+" installed; start explicitly";
  return true;
}
bool nativeStart(String& error,const String& prefix,const String& requested) {
  String key=requested.length()?requested:String("legacy");
  if(!validId(key)) {error="Invalid module ID";return false;}
  #if !defined(BOARD_IS_WAVESHARE_7B)
  if(key=="voice-assist"){error="Voice Assist requires Waveshare 7B";return false;}
#endif
  extensionCrashTrace("module start request",key.c_str());
  if(!extensionMayStart(key,error))return false;
  extensionCrashTrace("module permitted",key.c_str());
  if(find(key)) {error="Native module already running";return false;}
  if(!validModuleConfig(key,prefix)) {error="Invalid entity prefix";return false;}
  size_t index=0; while(index<NATIVE_MODULE_CAPACITY && slots[index]) ++index;
  if(index==NATIVE_MODULE_CAPACITY) {error="Running module limit reached";return false;}
  size_t runningCount=0;for(const auto* instance:slots)if(instance)++runningCount;
  const auto extraHeadroom=[&](){
    constexpr uint32_t internalCaps=MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT;
    return nativeExtraStartHeadroom(runningCount,heap_caps_get_free_size(internalCaps),
      heap_caps_get_largest_free_block(internalCaps));
  };
  if(!extraHeadroom()){error="Insufficient internal RAM headroom for an additional module";return false;}
  if(!deckFsReady()) {error="Storage unavailable";return false;}
  File f=LittleFS.open(pathFor(key),"r");
  if(!f || f.size()<52 || f.size()>NATIVE_MAX_ELF_BYTES) {error="Missing or invalid ELF size";return false;}
  size_t n=f.size();
  constexpr uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
  // Input allocation alone is not sufficient: leave room for relocation and
  // other users of PSRAM. The ELF loader still checks its own allocations.
  if(heap_caps_get_largest_free_block(caps)<n ||
     heap_caps_get_free_size(caps)<2*n+NATIVE_MIN_PSRAM_RESERVE) {
    error="Insufficient PSRAM headroom for ELF loading";return false;
  }
  auto* buf=static_cast<uint8_t*>(heap_caps_malloc(n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!buf) {error="Cannot allocate ELF input";return false;}
  size_t got=f.read(buf,n); f.close();
  if(got!=n) {heap_caps_free(buf);error="Cannot read ELF";return false;}
  auto* m=new(std::nothrow) Instance;
  if(!m) {heap_caps_free(buf);error="Cannot allocate module state";return false;}
  m->installedId=key; m->config=prefix;
  {File values=LittleFS.open(fieldPath(key),"r");if(values&&values.size()<=8192){if(deserializeJson(m->fieldValues,values)||!m->fieldValues.is<JsonObject>())m->fieldValues.clear();}if(values)values.close();}
  m->ha=nativeHaCreate();
  if(!m->ha){heap_caps_free(buf);delete m;error="Cannot allocate HA module context";return false;}
  if(esp_elf_init(&m->elf)!=0) {heap_caps_free(buf);nativeHaDestroy(m->ha);delete m;error="ELF init failed";return false;}
  nativeRuntimeSelect(&m->runtime);
  nativeHeapCheckpoint("before relocation",key);
  extensionCrashTrace("ELF relocate begin",key.c_str());
  int ret=esp_elf_relocate(&m->elf,buf,n);
  extensionCrashTrace(ret?"ELF relocate failed":"ELF relocate OK",key.c_str());
  nativeHeapCheckpoint("after relocation",key);
  heap_caps_free(buf);
  nativeRuntimeSelect(nullptr);
  if(ret) {error=String("ELF relocation failed: ")+ret+" "+m->runtime.missing;unload(m);return false;}
  if(!extraHeadroom()){error="Insufficient internal RAM after ELF relocation";unload(m);return false;}
  extensionCrashTrace("module callback begin",key.c_str());
  ret=m->invoke(TACTULA_NATIVE_START);
  extensionCrashTrace(ret?"module callback failed":"module callback OK",key.c_str());
  nativeHeapCheckpoint("after start callback",key);
  if(!ret&&key=="voice-assist"&&(!m->voicePreferenceAware||!m->voiceProcess||!m->sessionRun||!m->settingsControl)){
    error=m->voiceWorkerError?m->voiceWorkerError:"Voice Assist requires the module-owned session and inference workers from PR #49.";
    m->running=m->id.length()!=0;unload(m);return false;
  }
  bool duplicate=false;
  for(auto* other:slots) if(other && other->id==m->id) duplicate=true;
  if(ret || !m->id.length() || duplicate || m->runtime.overflow) {
    error=duplicate?"Duplicate runtime module ID":"Native start failed or no widget registered";
    if(!ret) m->running=true;
    unload(m);return false;
  }
  if(!extraHeadroom()){error="Insufficient internal RAM after module start";m->running=true;unload(m);return false;}
  if(key=="voice-assist"&&(!agentModuleSessionRegister(m,nativeSessionThunk)||!agentModuleSettingsRegister(m,nativeVoiceSettingsThunk))){error="Cannot register native voice provider or load settings";m->running=true;unload(m);return false;}
  m->running=true;m->lastTick=millis()-1000;slots[index]=m;if(key=="voice-assist"){m->voiceRegistered=true;agentModulePresent(true);}++rev;++entityRevision;++menuRevision;setStartError(key,"");return true;
}
bool nativeVoiceModelValidate(const uint8_t* data,size_t size){
  auto* m=find("voice-assist");
  if(!m||!m->running||m->inCall||agentWakeEnabled()||!data||size<8||size>256*1024)return false;
  m->voiceCandidate=data;m->voiceCandidateSize=size;m->voiceCandidateValid=false;
  int ret=m->invoke(TACTULA_NATIVE_MODEL_VALIDATE);
  bool ok=ret==0&&!m->runtime.overflow&&m->voiceCandidateValid;
  m->voiceCandidate=nullptr;m->voiceCandidateSize=0;m->voiceCandidateValid=false;
  return ok;
}
bool nativeStop(const String& requested,String& error) {
  String key=requested.length()?requested:String("legacy");
  for(auto& m:slots) if(m && m->installedId==key) {auto* old=m;m=nullptr;unload(old);return true;}
  error="Native module not running";return false;
}
bool nativeRemove(const String& requested,String& error) {
  String key=requested.length()?requested:String("legacy");
  if(!validId(key)) {error="Invalid module ID";return false;}
  if(find(key)) {error="Stop module before uninstalling";return false;}
  ++storageRevision;
  if(!deckFsReady() || !LittleFS.remove(pathFor(key))) {error="Cannot remove module";return false;}
  LittleFS.remove(settingsPath(key));LittleFS.remove(fieldPath(key));
  bootInstalled.erase(std::remove(bootInstalled.begin(),bootInstalled.end(),key),bootInstalled.end());
  setStartError(key,"");return true;
}
bool nativeConfigure(const String& key,bool autostart,const String& config,String& error) {
  if(!validId(key) || !deckFsReady() || !LittleFS.exists(pathFor(key))) {error="Module not installed";return false;}
  if(!validModuleConfig(key,config)) {error="Invalid module configuration";return false;}
  ++storageRevision;
  if(!writeSettings(key,Settings{autostart,config})) {error="Cannot save module settings";return false;}
  if(key=="media-player")if(auto* m=find(key)){
    if(m->config!=config){m->config=config;++rev;++entityRevision;++menuRevision;}
  }
  return true;
}
bool nativeFieldSave(const String& id,const String& scope,const String& payload,String& error){
  auto* m=find(id);if(!m||!m->running){error="Start module before configuring";return false;}
  if(!validFieldScope(*m,scope)||payload.length()>4096){error="Invalid settings payload";return false;}
  JsonDocument incoming;if(deserializeJson(incoming,payload)||!incoming.is<JsonObject>()){error="Invalid settings JSON";return false;}
  JsonDocument next;next.set(m->fieldValues);
  for(JsonPair pair:incoming.as<JsonObject>()){
    const NativeField* field=nullptr;for(const auto& f:m->fields)if(f.key==pair.key().c_str()){field=&f;break;}
    if(!field||field->kind=="action"||!pair.value().is<const char*>()||(field->perDevice&&!scope.length())){error="Unknown field or missing device";return false;}
    String value=pair.value().as<const char*>();
    if(field->kind=="password"&&!value.length())continue;
    if(!validFieldValue(*field,value)){error="Invalid value for "+field->label;return false;}
    next[field->perDevice?scope:String("_")][field->key]=value;
  }
  if(measureJson(next)>8192){error="Settings storage limit reached";return false;}
  String path=fieldPath(id),tmp=path+".tmp";File file=LittleFS.open(tmp,"w");
  if(!file){error="Cannot save module settings";return false;}
  size_t written=serializeJson(next,file);file.close();
  if(written!=measureJson(next)||!LittleFS.rename(tmp,path)){LittleFS.remove(tmp);error="Cannot commit module settings";return false;}
  bool pairChanged=false;
  if(m->voiceOrbEnabled){
    for(const char* key:{"orb_satellite","orb_heard_entity","orb_reply_entity","orb_captions","orb_enabled"})
      if(strcmp(m->fieldValues["_"][key]|"",next["_"][key]|""))pairChanged=true;
  }
  m->fieldValues.set(next);
  if(m->voiceOrbEnabled){
    if(pairChanged){m->voiceOrb->clear();m->orbHeard={};m->orbReply={};m->orbPairStatus=0;m->mqttCommands.clear();}
    if(!strcmp(m->fieldValues["_"]["orb_enabled"]|"1","0"))m->voiceOrb->clear();
    if(!strcmp(m->fieldValues["_"]["orb_captions"]|"0","0"))m->voiceOrb->heard[0]=m->voiceOrb->reply[0]=0;
  }
  m->clearSurfaces();++rev;++entityRevision;++menuRevision;return true;
}
// Optional packed web assets precede the existing 48-byte identity footer.
 // Directory trailer: TACTWEB1 + three little-endian uint32 lengths (HTML/CSS/JS).
 static bool webAssetLayout(File& f,size_t offsets[3],size_t lengths[3]){
   const size_t total=f.size();if(total<120)return false;
   uint8_t tail[20]{};
   if(!f.seek(total-68)||f.read(tail,sizeof(tail))!=sizeof(tail)||memcmp(tail,"TACTWEB1",8))return false;
   size_t sum=0;
   for(unsigned i=0;i<3;++i){const uint8_t* p=tail+8+4*i;lengths[i]=uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);if(lengths[i]>32768)return false;sum+=lengths[i];}
   if(!lengths[0]||!lengths[2]||sum>total-68-52)return false;
   offsets[0]=total-68-sum;offsets[1]=offsets[0]+lengths[0];offsets[2]=offsets[1]+lengths[1];return true;
 }
 bool nativeWebAsset(const String& id,const String& name,String& out){
   if(!validId(id)||!find(id))return false;
   unsigned index=name=="page.html"?0:name=="page.css"?1:name=="page.js"?2:3;
   if(index==3)return false;
   File f=LittleFS.open(pathFor(id),"r");size_t off[3],len[3];
   if(!f||!webAssetLayout(f,off,len)||!f.seek(off[index])||!out.reserve(len[index]))return false;
   char chunk[512];size_t left=len[index];
   while(left){size_t n=std::min(left,sizeof(chunk)-1);if(f.read((uint8_t*)chunk,n)!=n)return false;chunk[n]=0;if(memchr(chunk,0,n)||!out.concat(chunk))return false;left-=n;}
   return out.length()==len[index];
 }
bool nativeWebPage(const String& id,const String& scope,String& json,String& error){
  auto* m=find(id);if(!m||!m->running||!validFieldScope(*m,scope)){error="Module or device unavailable";return false;}
  m->livePage.clear();m->livePage.to<JsonArray>();m->invoke(TACTULA_NATIVE_WEB_STATUS,nullptr,scope.c_str());
  serializeJson(m->livePage,json);m->livePage.clear();return true;
}
bool nativeWebAction(const String& id,const String& scope,const String& key,String& error){
  auto* m=find(id);if(!m||!m->running||!scope.length()||!validFieldScope(*m,scope)){error="Module or device unavailable";return false;}
  bool allowed=false;for(const auto& f:m->fields)if(f.key==key&&f.kind=="action")allowed=true;
  if(!allowed){error="Unknown module action";return false;}
  m->webActionDone=false;m->invoke(TACTULA_NATIVE_WEB_ACTION,key.c_str(),scope.c_str());
  if(!m->webActionDone){error="Module action failed";return false;}++rev;return true;
}
bool nativeResumeAutostart(String& error) {
  if(!bootBlocked) return true;
  if(!deckFsReady() || (LittleFS.exists(BOOT_GUARD)&&!LittleFS.remove(BOOT_GUARD))) {
    error="Cannot clear recovery marker";return false;
  }
  bootBlocked=false;bootFinished=true;++rev;return true;
}
void nativeAutostartTick() {
  if(bootBlocked||bootFinished)return;
  // The web loop dispatches/consumes the extension index worker before this
  // tick. Do not scan settings, write the boot guard or start an ELF while
  // that worker (or an install/refresh) is accessing the same LittleFS files.
  // Wait cooperatively, before consuming any queue entries or arming recovery.
  static bool waitingForExtensionIo=false;
  if(extensionBusy()){
    if(!waitingForExtensionIo){
      waitingForExtensionIo=true;
      debugSerial.println("Native autostart: waiting for extension I/O");
    }
    return;
  }
  if(waitingForExtensionIo){
    waitingForExtensionIo=false;
    debugSerial.println("Native autostart: extension I/O idle; continuing");
  }
  if(!bootChecked) {
    if(!deckFsReady()) return;
    // An interrupted replacement leaves the old image as .rollback.
    // Restore it before considering autostart. Never run it automatically
    // after an interrupted update, even on an ordinary power-cycle.
    bool interrupted=false;
    std::vector<String> backups;
    File dir=LittleFS.open(DIR);
    if(dir&&dir.isDirectory()){
      for(File file=dir.openNextFile();file;file=dir.openNextFile()){
        String name=file.name();int slash=name.lastIndexOf('/');if(slash>=0)name=name.substring(slash+1);
        if(!file.isDirectory()&&name.endsWith(".elf.rollback")){
          String id=name.substring(0,name.length()-13);if(validId(id))backups.push_back(id);
        }
        file.close();
      }
      dir.close();
    }
    for(const auto& id:backups){
      interrupted=true;String path=pathFor(id);
      if((!LittleFS.exists(path)||LittleFS.remove(path))&&LittleFS.rename(path+".rollback",path))
        setStartError(id,"Interrupted update: previous module restored");
      else setStartError(id,"Interrupted update: backup recovery failed");
    }
    bootChecked=true;firstTick=millis();
    bootInstalled=installedIds();++rev;
    if(interrupted)++storageRevision;
    const auto reset=esp_reset_reason();
    bootBlocked=interrupted || LittleFS.exists(BOOT_GUARD) ||
      reset==ESP_RST_PANIC || reset==ESP_RST_INT_WDT ||
      reset==ESP_RST_TASK_WDT || reset==ESP_RST_WDT;
    if(bootBlocked) {
      // Persist recovery even if the next reset is an ordinary restart.
      if(!LittleFS.exists(BOOT_GUARD)) {File guard=LittleFS.open(BOOT_GUARD,"w");if(guard){guard.print("recovery");guard.close();}}
      debugSerial.println("Native autostart: recovery mode; automatic loading suppressed");return;
    }
    for(const auto& id:bootInstalled) if(readSettings(id).autostart) bootQueue.push_back(id);
    std::vector<String> priority;deckStartupModuleOrder(priority);
    std::stable_sort(bootQueue.begin(),bootQueue.end(),[&](const String& a,const String& b){
      return std::find(priority.begin(),priority.end(),a)<std::find(priority.begin(),priority.end(),b);
    });
    if(bootQueue.empty()) bootFinished=true;
  }
  if(bootBlocked || bootFinished || millis()-firstTick<150) return;
  if(bootIndex<bootQueue.size()) {
    // Allow the display to settle between ELF loads, not merely between
    // their start timestamps. Keep the original S3 startup cadence.
#if defined(BOARD_IS_JC8012P4A1C)
    constexpr uint32_t autoStartGapMs=150;
#else
    constexpr uint32_t autoStartGapMs=150;
#endif
    if(millis()-lastAutoStart<autoStartGapMs) return;
    lastAutoStart=millis();
    const String id=bootQueue[bootIndex++];++rev;
    if(find(id) || !LittleFS.exists(pathFor(id))) return;
    const Settings settings=readSettings(id);
    if(!settings.autostart) return;
    if(!bootArmed) {
      File guard=LittleFS.open(BOOT_GUARD,"w");
      if(!guard) {bootBlocked=true;++rev;return;}
      bool ok=guard.print("pending")==7;guard.close();
      if(!ok) {bootBlocked=true;++rev;return;}
      bootArmed=true;
    }
    String error;
    const uint32_t startedAt=millis();
    debugSerial.printf("Native autostart %s loading at %lu ms\n",id.c_str(),(unsigned long)startedAt);
    logDmaHeap("module before",id.c_str());
    const bool ok=nativeStart(error,settings.config,id);
    const uint32_t elapsed=millis()-startedAt;
    logDmaHeap("module after",id.c_str());
#if defined(BOARD_IS_JC8012P4A1C)
    lastAutoStart=millis();
#endif
    if(!ok) {
      setStartError(id,error);
      debugSerial.printf("Native autostart %s failed after %lu ms: %s\n",id.c_str(),(unsigned long)elapsed,error.c_str());
    } else debugSerial.printf("Native autostart %s started (%lu ms)\n",id.c_str(),(unsigned long)elapsed);
    return;
  }
  if(!bootStableSince) bootStableSince=millis();
  if(millis()-bootStableSince>=30000) {
    if(bootArmed && !LittleFS.remove(BOOT_GUARD)) {bootBlocked=true;return;}
    bootFinished=true;bootQueue.clear();
  }
}
// Called only on the MQTT owner loop, not the PubSubClient worker.
bool nativeQueueMqttCommand(const String& id,const String& action,const String& text,uint32_t number){
  if(id.length()>31||action.length()>31||text.length()>128||!slug(id.c_str())||!slug(action.c_str()))return false;
  auto* m=find(id);
  if(!m||!m->running||!m->mqttCommandsEnabled||m->mqttCommands.size()>=4)return false;
  if(m->voiceOrbEnabled&&(m->fieldValues["_"]["orb_satellite"]|"")[0])return false;
  m->mqttCommands.push_back({action,text,number,millis()});return true;
}
// Read the existing HA websocket cache, not the network. No second connection,
// token, microphone, automation or MQTT forwarding is needed.
static void tickPairedOrb(Instance& m,uint32_t now){
  if(!m.voiceOrbEnabled||now-m.orbHaPoll<100)return;
  m.orbHaPoll=now;
  JsonObjectConst prefs=m.fieldValues["_"].as<JsonObjectConst>();
  const char* satellite=prefs["orb_satellite"]|"";
  if(!*satellite){m.orbPairStatus=0;return;}
  if(haLink()!=HA_CONNECTED){
    m.orbPairStatus=3;m.voiceOrb->clear();m.orbHeard={};m.orbReply={};return;
  }
  HaEntity state;
  const char* action=nullptr;
  if(haGetFreshEntity(satellite,state)&&state.known)action=voice_orb::haAction(state.state.c_str());
  m.orbPairStatus=action?2:1;
  if(!action){m.voiceOrb->clear();m.orbHeard={};m.orbReply={};return;}
  const bool enabled=strcmp(prefs["orb_enabled"]|"1","0")!=0;
  const bool captions=enabled&&!strcmp(prefs["orb_captions"]|"0","1");
  if(enabled)m.voiceOrb->command(action,"",now);else m.voiceOrb->clear();
  if(!captions){m.orbHeard={};m.orbReply={};return;}
  auto caption=[&](const char* key,const char* command,voice_orb::CaptionBaseline& baseline){
    const char* id=prefs[key]|"";
    HaEntity captionState;
    if(!*id||!haGetFreshEntity(id,captionState)||!captionState.known){baseline={};return;}
    const char* value=captionState.state.c_str();
    const bool fresh=baseline.update(value);
    if(fresh&&m.voiceOrb->phase!=voice_orb::Idle&&strlen(value)<=128)
      m.voiceOrb->command(command,value,now);
  };
  caption("orb_heard_entity","orb-heard",m.orbHeard);
  caption("orb_reply_entity","orb-reply",m.orbReply);
}
// Called on the owner loop. Validate and replace the whole projection atomically.
bool nativeSetTimerMirrors(const String& body){
  auto* m=find("advanced-timers");
  if(!m||!m->running||!m->mqttStateEnabled||body.length()>2048)return false;
  JsonDocument doc;
  if(deserializeJson(doc,body)||!doc.is<JsonObject>()||!doc["instance"].is<uint32_t>()||
     doc["instance"].as<uint32_t>()!=m->mqttStateInstance||!doc["version"].is<int>()||
     doc["version"].as<int>()!=1||!doc["records"].is<JsonArray>())return false;
  auto rows=doc["records"].as<JsonArrayConst>();
  if(rows.size()>6)return false;
  for(JsonObjectConst row:rows){
    const char* key=row["key"]|"",*name=row["name"]|"",*state=row["state"]|"",*scope=row["scope"]|"";
    if(strlen(key)<9||strlen(key)>28||strlen(name)==0||strlen(name)>48||
       (strcmp(state,"running")&&strcmp(state,"paused")&&strcmp(state,"finished"))||
       (strcmp(scope,"room")&&strcmp(scope,"global")))return false;
    for(const char* p=key;*p;++p)if(!((*p>='0'&&*p<='9')||(*p>='a'&&*p<='f')||*p==':'))return false;
    if(!row["value"].is<uint32_t>()||!row["total"].is<uint32_t>()||!row["original"].is<uint32_t>())return false;
    auto value=row["value"].as<uint32_t>(),total=row["total"].as<uint32_t>(),original=row["original"].as<uint32_t>();
    if(!original||original>total||total>86399||value>total||(!strcmp(state,"finished")&&value))return false;
    unsigned seen=0;for(JsonObjectConst other:rows)if(!strcmp(other["key"]|"",key))++seen;
    if(seen!=1)return false;
  }
  JsonDocument next;if(!next.set(rows)||next.overflowed())return false;
  m->timerMirrors=std::move(next);m->timerMirrorsAt=millis();return true;
}
void nativeMqttStates(std::vector<std::pair<String,String>>& out){
  for(auto* m:slots)if(m&&m->running&&m->mqttStateEnabled&&m->mqttState.length()&&
      millis()-m->mqttStateAt<3500&&slug(m->id.c_str()))
    out.emplace_back(m->id,m->mqttState);
}
void nativeTick() {
  nativeAutostartTick();
  // Audio inference is wholly off the UI loop. Handle worker failures
  // here, on the owner task, after the worker has returned from ELF code.
  for(auto*& m:slots) if(m&&m->voiceFault.load()){
    setStartError(m->installedId,"Voice inference worker failed");
    auto* old=m;m=nullptr;unload(old);
  }
  for(auto* m:slots)if(m&&m->running)tickPairedOrb(*m,millis());
  for(auto*& m:slots) if(m && (millis()-m->lastTick>=1000 || (m->voiceOrbEnabled&&!m->mqttCommands.empty()))) {
    m->lastTick=millis();
    if(m->invoke(TACTULA_NATIVE_TICK) || m->runtime.overflow) {setStartError(m->installedId,"Module stopped after runtime error");auto* old=m;m=nullptr;unload(old);}
  }
}
bool nativeVoiceOrbSnapshot(VoiceOrbSnapshot& out){
  // The UI calls this on every loop pass; avoid a temporary Arduino String
  // or heap allocation on devices that do not run Assist Display.
  Instance* m=nullptr;
  for(auto* candidate:slots)if(candidate&&candidate->running&&candidate->voiceOrbEnabled){m=candidate;break;}
  if(!m)return false;
  JsonObjectConst fields=m->fieldValues["_"].as<JsonObjectConst>();
  if(!strcmp(fields["orb_enabled"]|"1","0")){m->voiceOrb->clear();return false;}
  m->voiceOrb->expire(millis());
  out.captions=!strcmp(fields["orb_captions"]|"0","1");
  if(!out.captions)m->voiceOrb->heard[0]=m->voiceOrb->reply[0]=0;
  out.phase=m->voiceOrb->phase;
  if(out.phase==voice_orb::Listening&&!strcmp(fields["orb_listening"]|"1","0"))out.phase=0;
  if(out.captions&&out.phase){strlcpy(out.heard,m->voiceOrb->heard,sizeof(out.heard));strlcpy(out.reply,m->voiceOrb->reply,sizeof(out.reply));}
  const char* key=out.phase==voice_orb::Listening?"orb_blue":out.phase==voice_orb::Thinking?"orb_violet":"orb_gold";
  const uint32_t defaults[]={0,0x32b9ff,0xbd72ff,0xffd64a};
  const uint32_t accents[]={0,0x7667ff,0x7956ec,0xff9e32};
  out.colour=defaults[out.phase];out.accent=accents[out.phase];
  const char* colour=fields[key]|"auto";
  if(colour[0]=='#'&&strlen(colour)==7){out.colour=strtoul(colour+1,nullptr,16)&0xffffff;if(out.colour!=defaults[out.phase])out.accent=out.colour;}
  return true;
}
void nativeEntities(std::vector<String>& out) {
  std::vector<HaAttributeRequest> requests;
  std::vector<String> projectionOnly;
  for(auto* m:slots) if(m) {
    if(m->entity.length()) out.push_back(m->entity);
    for(const auto& e:m->entities) out.push_back(e);
    if(m->voiceOrbEnabled){
      JsonObjectConst prefs=m->fieldValues["_"].as<JsonObjectConst>();
      const char* satellite=prefs["orb_satellite"]|"";
      if(*satellite&&strlen(satellite)<HA_RAW_ID&&validEntity(satellite)&&String(satellite).startsWith("assist_satellite.")){
        out.push_back(satellite);
        if(!strcmp(prefs["orb_captions"]|"0","1"))for(const char* key:{"orb_heard_entity","orb_reply_entity"}){
          const char* id=prefs[key]|"";
          if(*id&&strlen(id)<HA_RAW_ID&&validEntity(id)&&String(id).startsWith("sensor."))out.push_back(id);
        }
      }
    }
    if(m->settingIsEntity){
      for(const auto& e:m->selections){
        out.push_back(e);
        // An array consumer remains projection-only even when the cache is full.
        bool arrayConsumer=m->discoveryArray.length()>0;
        for(const auto& p:m->attributes)if(p.array)arrayConsumer=true;
        // Old News ELFs used the legacy full-state accessor. Fail closed until updated.
        if(!m->entityPolicy&&m->id=="news")arrayConsumer=true;
        if(arrayConsumer&&e.startsWith("sensor.")&&std::find(projectionOnly.begin(),projectionOnly.end(),e)==projectionOnly.end())projectionOnly.push_back(e);
        for(const auto& p:m->attributes){
          HaAttributeRequest request{};
          strlcpy(request.entity,e.c_str(),sizeof(request.entity));strlcpy(request.attribute,p.attribute.c_str(),sizeof(request.attribute));
          strlcpy(request.member,p.member.c_str(),sizeof(request.member));request.array=p.array;request.textLimit=p.textLimit;
          if(requests.size()<HA_ATTRIBUTE_LIMIT&&std::find(requests.begin(),requests.end(),request)==requests.end())requests.push_back(request);
        }
      }
      // Details can be opened from a dashboard entity that was not selected
      // in the extension settings. Keep the open surface subscribed too.
      for(const auto& surface:m->surfaces)if(surface.detail&&surface.selection.length())
        out.push_back(surface.selection);
    }
  }
  haSetModuleSubscriptions(out,requests,projectionOnly);
}
NativeWidgetState nativeWidgetState(const String& key) {
  if(!key.startsWith("module:"))return NativeWidgetState::Missing;
  const int sep=key.indexOf(':',7);if(sep<0)return NativeWidgetState::Missing;
  const String id=key.substring(7,sep);
  if(!bootChecked)return NativeWidgetState::Starting;
  if(find(id))return NativeWidgetState::WidgetUnavailable;
  for(const auto& item:startErrors)if(item.id==id)return NativeWidgetState::Failed;
  if(!bootBlocked&&!bootFinished)
    for(size_t i=bootIndex;i<bootQueue.size();++i)if(bootQueue[i]==id)return NativeWidgetState::Starting;
  if(std::find(bootInstalled.begin(),bootInstalled.end(),id)==bootInstalled.end())return NativeWidgetState::Missing;
  return bootBlocked?NativeWidgetState::Recovery:NativeWidgetState::Stopped;
}
bool nativeStarting(const String& key){return nativeWidgetState(key)==NativeWidgetState::Starting;}
uint32_t nativeEntityRevision(){return entityRevision;}
uint32_t nativeRevision(){return rev;}
uint32_t nativeMenuRevision(){return menuRevision;}
bool nativeAutostartRecovery(){return bootBlocked;}
bool nativeView(const String& key,ModuleWidgetView& view,const String& selection,bool selected) {
  for(auto* m:slots) if(m && m->view(key,view,selection,selected)) return true;
  return false;
}
static lv_obj_t* nativeScrollControl(lv_obj_t* obj) {
  if(!obj||lv_obj_has_flag(obj,LV_OBJ_FLAG_HIDDEN))return nullptr;
  if(lv_obj_has_flag(obj,LV_OBJ_FLAG_SCROLLABLE)&&lv_obj_has_flag(obj,LV_OBJ_FLAG_CLICKABLE)&&
     lv_obj_get_width(obj)>1&&lv_obj_get_height(obj)>1&&
     (lv_obj_get_scroll_bottom(obj)>0||lv_obj_get_scroll_top(obj)>0))return obj;
  for(uint32_t i=0;i<lv_obj_get_child_count(obj);++i)
    if(auto* child=nativeScrollControl(lv_obj_get_child(obj,i)))return child;
  return nullptr;
}
lv_obj_t* nativeDragControl(lv_obj_t* tile) {
  for(auto* m:slots)if(m&&m->running)for(auto& s:m->surfaces)if(s.tile==tile){
    if(s.dragArc&&!lv_obj_has_flag(s.dragArc,LV_OBJ_FLAG_HIDDEN)&&lv_obj_has_flag(s.dragArc,LV_OBJ_FLAG_CLICKABLE))return s.dragArc;
    if(auto* scroll=nativeScrollControl(s.root))return scroll;
  }
  return nullptr;
}
bool nativeActionPending(lv_obj_t* tile) {
  for(auto* m:slots)if(m&&m->running)for(const auto& s:m->surfaces)
    if(s.tile==tile&&s.pendingAction)return true;
  return false;
}
bool nativeDispatchAction(lv_obj_t* tile,bool allowed,String* detailWidget) {
  if(detailWidget)*detailWidget="";
  if(current)return false;
  for(auto* m:slots)if(m&&m->running&&!m->inCall)for(auto& s:m->surfaces) {
    if(s.tile!=tile||!s.pendingAction)continue;
    uint32_t action=s.pendingAction;s.pendingAction=0;
    if(!allowed)return false;
    // Reject an action captured against a default which has since changed.
    if(s.inheritsMediaDefault&&s.selection!=moduleDefault(*m))return false;
    if(s.mediaOrigin.length()&&s.selection!=s.mediaOrigin&&!deckui::nativeMediaOutputAllowed(s.selection)){
      s.selection=s.mediaOrigin;s.haKnown=false;s.haVersion=0;s.lastFrame=millis()-1000;++entityRevision;return false;
    }
    for(size_t i=0;i<m->widgetCount;++i) {
      const auto& w=m->widgets[i];
      if(s.key!=String("module:")+m->id+":"+w.key)continue;
      const int result=m->invoke(TACTULA_NATIVE_ACTION,w.key.c_str(),s.selection.c_str(),s.root,s.width,s.height,0,action,s.options);
      // No rendering/modal work while the ELF is executing or while this
      // surface reference is live. Return the bounded same-module target.
      if(!result&&detailWidget&&m->detailRequest&&m->detailRequest<=m->widgetCount)
        *detailWidget=m->widgets[m->detailRequest-1].key;
      m->detailRequest=0;
      // Reflect accepted local actions on the next UI pass as well.
      s.lastFrame=millis()-1000;
      ++rev;return true;
    }
  }
  return false;
}
bool nativeFrame(lv_obj_t* tile) {
  if(!tile || current)return false;
  const uint32_t now=millis();
  for(auto* m:slots)if(m&&m->running&&!m->inCall) {
    for(size_t j=0;j<m->surfaces.size();++j) {
      auto& surface=m->surfaces[j];
      if(surface.tile!=tile)continue;
      if(surface.inheritsMediaDefault&&surface.selection!=moduleDefault(*m)){
        // Recreate the persistent surface for the new entity, dropping any
        // old drag state or pending controls before they can be dispatched.
        return m->render(surface.key,String(),false,tile,surface.width,surface.height,surface.options,false);
      }
      if(surface.mediaOrigin.length()&&surface.selection!=surface.mediaOrigin&&!deckui::nativeMediaOutputAllowed(surface.selection)){
        surface.selection=surface.mediaOrigin;surface.haKnown=false;surface.haVersion=0;surface.lastFrame=now-1000;++entityRevision;
      }
      for(size_t i=0;i<m->widgetCount;++i) {
        const auto& w=m->widgets[i];
        if(!w.persistentRender||!w.frameMs||surface.key!=String("module:")+m->id+":"+w.key)continue;
        // HA WebSocket events update the shared cache on the worker.
        // Render changed selected entities promptly on the UI thread, rather
        // than waiting for the module's periodic animation/settling interval.
        uint32_t haVersion=0;
        bool haKnown=false,haChanged=false;
        if(m->settingIsEntity&&surface.selection.length()){
          haKnown=haEntityRevision(surface.selection,haVersion);
          haChanged=haKnown!=surface.haKnown||haVersion!=surface.haVersion;
        }
        if(!haChanged&&now-surface.lastFrame<(surface.dragging?80u:w.frameMs))return false;
        surface.haKnown=haKnown;surface.haVersion=haVersion;
        surface.lastFrame=now;
        auto* root=surface.root;
        const bool wasDragging=surface.dragging;
        const bool wasInteractive=surface.dragArc&&lv_obj_has_flag(surface.dragArc,LV_OBJ_FLAG_CLICKABLE)&&!lv_obj_has_flag(surface.dragArc,LV_OBJ_FLAG_HIDDEN);
        m->renderDone=false;
        if(m->invoke(TACTULA_NATIVE_RENDER,w.key.c_str(),surface.selection.c_str(),root,surface.width,surface.height,TACTULA_RENDER_FRAME,0,surface.options)||!m->renderDone) {
          // Disable the failing widget's frame scheduling; fall back through
          // the normal revision-driven renderer on the next UI sync.
          m->widgets[i].frameMs=0;
          lv_obj_delete(root);
          ++rev;
        } else if(surface.dragArc) {
          const bool interactive=lv_obj_has_flag(surface.dragArc,LV_OBJ_FLAG_CLICKABLE)&&!lv_obj_has_flag(surface.dragArc,LV_OBJ_FLAG_HIDDEN);
          // Initial HA state can arrive after CREATE. Periodic rendering can
          // also change dial layout as modes appear/disappear. Recompute
          // zones before the next touch, but avoid redundant layout passes
          // while a captured drag remains interactive.
          if(!wasDragging||interactive!=wasInteractive)deckui::invalidateSwipeZones();
        }
        return true;
      }
    }
  }
  return false;
}
bool nativeWidgetHasDetail(const String& key) {
  for(auto* m:slots)if(m&&m->running)
    for(size_t i=0;i<m->widgetCount;++i)
      if(m->widgets[i].detail&&key==String("module:")+m->id+":"+m->widgets[i].key)return true;
  return false;
}
String nativeMediaPlayerSelection(const String& selection) {
  auto* m=find("media-player");
  if(!m||!m->running)return selection;
  return resolvedSelection(m->id,m->config,selection,true);
}
bool nativeDetailAvailable(const String& entity) {
  if(!validEntity(entity.c_str())||entity.length()>=64)return false;
  const int dot=entity.indexOf('.');
  for(auto* m:slots)if(m&&m->running&&m->settingIsEntity&&m->settingIntegration==entity.substring(0,dot))
    for(size_t i=0;i<m->widgetCount;++i)if(m->widgets[i].detail)return true;
  return false;
}
bool nativeRenderDetail(const String& entity,lv_obj_t* tile,int width,int height,bool mediaSwitch) {
  if(!validEntity(entity.c_str())||entity.length()>=64)return false;
  const int dot=entity.indexOf('.');
  for(auto* m:slots)if(m&&m->running&&m->settingIsEntity&&m->settingIntegration==entity.substring(0,dot))
    for(size_t i=0;i<m->widgetCount;++i){
      const auto& w=m->widgets[i];
      if(w.detail&&m->render(String("module:")+m->id+":"+w.key,entity,true,tile,width,height,w.detailOptions,true)){
        if(mediaSwitch&&m->id=="media-player")for(auto& surface:m->surfaces)if(surface.tile==tile){
          surface.mediaOrigin=entity;surface.mediaOutputs.clear();surface.mediaOutputs.push_back(entity);
          std::vector<String> outputs;deckui::nativeMediaOutputs(outputs);
          for(const auto& output:outputs){
            if(surface.mediaOutputs.size()>=16)break;
            if(output!=entity)surface.mediaOutputs.push_back(output);
          }
          surface.lastFrame=millis()-1000;break;
        }
        return true;
      }
    }
  return false;
}
bool nativeRenderWidgetDetail(lv_obj_t* source,const String& widget,lv_obj_t* tile,int width,int height) {
  if(!source||!tile||current||!widget.length())return false;
  for(auto* m:slots)if(m&&m->running)for(const auto& s:m->surfaces)if(s.tile==source&&explicitDetailSource(*m,s)){
    for(size_t i=0;i<m->widgetCount;++i){
      const auto& w=m->widgets[i];
      if(w.key!=widget||!w.persistentRender)continue;
      // Copy before render, which can grow/reallocate the surfaces vector.
      const String key=String("module:")+m->id+":"+w.key,entity=s.selection;
      return m->render(key,entity,true,tile,width,height,w.detailOptions,true,true);
    }
    return false;
  }
  return false;
}
// One compact indicator at a time, deterministic slot order. Other modules
// may opt in without special-casing Timers in firmware.
bool nativeGlobalStatus(String& module,char (&text)[25],String* icon){
  if(icon)*icon="";
  for(auto* m:slots)if(m&&m->running&&m->globalCount&&m->globalWidget.length()){
    module=m->id;strlcpy(text,m->globalText,sizeof(text));
    if(icon)for(size_t i=0;i<m->widgetCount;++i)if(m->widgets[i].key==m->globalWidget){
      *icon=m->widgets[i].icon;break;
    }
    return true;
  }
  module="";text[0]=0;return false;
}
bool nativeRenderGlobalDetail(const String& module,lv_obj_t* tile,int width,int height){
  auto* m=find(module);
  if(!m||!m->running||!m->globalWidget.length()||!m->globalCount||current)return false;
  for(size_t i=0;i<m->widgetCount;++i)if(m->widgets[i].key==m->globalWidget&&m->widgets[i].persistentRender){
    const auto& w=m->widgets[i];
    return m->render(String("module:")+m->id+":"+w.key,String(),true,tile,width,height,w.detailOptions,true);
  }
  return false;
}
bool nativeDetailAlive(lv_obj_t* tile,lv_obj_t* source) {
  for(auto* m:slots)if(m&&m->running)for(const auto& s:m->surfaces)if(s.tile==tile&&s.detail){
    if(!s.explicitDetail)return true;
    for(const auto& origin:m->surfaces)if(origin.tile==source&&origin.selection==s.selection&&explicitDetailSource(*m,origin))return true;
    return false;
  }
  return false;
}
bool nativeRender(const String& key,const String& selection,bool selected,lv_obj_t* tile,int width,int height,const String& options) {
  for(auto* m:slots)if(m&&m->render(key,selection,selected,tile,width,height,options))return true;
  return false;
}
bool nativeSelectionOptions(const String& module,String& json,String& error) {
  auto* m=find(module);
  if(m&&m->running&&m->installedId=="assist-display"&&m->voiceOrbEnabled){
    // Query the live Assist domain, not the dashboard entity catalogue. Use
    // device registry identity to associate transcript sensors with a satellite.
    // Fixed template: no browser-supplied expression or entity IDs.
    const String tmpl=R"JINJA({% set ns = namespace(options=[]) %}
{% for e in (states.assist_satellite | sort(attribute='name'))[:64] %}
{% set ns.options = ns.options + [{'value': e.entity_id, 'label': e.name, 'role': 'satellite'}] %}
{% set device = device_id(e.entity_id) %}
{% if device %}
{% for id in device_entities(device) | select('match','^sensor[.]') %}
{% set name = state_attr(id, 'friendly_name') or id %}
{% if id.endswith('_last_heard') or name.lower().endswith('last heard') %}
{% set ns.options = ns.options + [{'value': id, 'label': name, 'role': 'heard', 'satellite': e.entity_id}] %}
{% elif id.endswith('_last_reply') or name.lower().endswith('last reply') %}
{% set ns.options = ns.options + [{'value': id, 'label': name, 'role': 'reply', 'satellite': e.entity_id}] %}
{% endif %}
{% endfor %}
{% endif %}
{% endfor %}
{{ {'options': ns.options} | to_json }})JINJA";
    String raw;if(!haRenderTemplate(tmpl,raw,error))return false;
    JsonDocument source;
    if(deserializeJson(source,raw)||!source["options"].is<JsonArray>()){
      error="Invalid Assist satellite discovery response";return false;
    }
    JsonDocument doc;JsonArray options=doc["options"].to<JsonArray>();
    for(JsonObjectConst item:source["options"].as<JsonArrayConst>()){
      const String value=item["value"]|"",role=item["role"]|"",satellite=item["satellite"]|"";
      if(!validEntity(value.c_str()))continue;
      if(role=="satellite"){
        if(!value.startsWith("assist_satellite.")||value.length()>=HA_RAW_ID)continue;
      }else if(role=="heard"||role=="reply"){
        if(!value.startsWith("sensor.")||value.length()>=64||
           !satellite.startsWith("assist_satellite.")||satellite.length()>=HA_RAW_ID||!validEntity(satellite.c_str()))continue;
      }else continue;
      JsonObject row=options.add<JsonObject>();
      row["value"]=value;row["label"]=String(item["label"]|value.c_str());row["role"]=role;
      if(role!="satellite")row["satellite"]=satellite;
    }
    if(doc.overflowed()){error="Not enough memory for Assist satellites";return false;}
    serializeJson(doc,json);return true;
  }
  if(!m||!m->selectionLimit){error="Module device selector unavailable";return false;}
  // Integration identifier is validated when registered, never supplied by the web client.
  String tmpl;
  // News discovery must filter on HA before the 32-option response cap.
  // Empty lists remain valid feeds (e.g. weather warnings with no alerts).
  String filter=m->discoveryArray;
  // Backward compatibility for pre-policy News ELFs.
  if(!m->entityPolicy&&m->id=="news")filter="entries";
  if(m->settingIsEntity&&filter.length())
    tmpl="{% for e in states."+m->settingIntegration+" | sort(attribute='name') %}{% set rows = e.attributes.get('"+filter+"') %}"
      "{% if rows is sequence and rows is not string and rows is not mapping %}"
      "{{ e.entity_id }}|{{ (e.name or e.entity_id) | replace('|',' ') }}\n{% endif %}{% endfor %}";
  else if(m->settingIsEntity)tmpl="{% for e in states."+m->settingIntegration+" %}{{ e.entity_id }}|{{ (e.name or e.entity_id) | replace('|',' ') | replace('\\n',' ') }}\\n{% endfor %}";
  else tmpl="{% for d in integration_entities('"+m->settingIntegration+"') | map('device_id') | reject('none') | unique %}"
    "{% if not device_attr(d, 'via_device_id') %}{{ (device_attr(d, 'identifiers') | list | first)[1] }}|"
    "{{ (device_attr(d, 'name_by_user') or device_attr(d, 'name') or '') | replace('|',' ') | replace('\\n',' ') }}\\n{% endif %}{% endfor %}";
  // Render a real newline between records.
  tmpl.replace("\\n","\n");
  String raw;if(!haRenderTemplate(tmpl,raw,error))return false;
  JsonDocument doc;JsonArray options=doc["options"].to<JsonArray>();
  int at=0;
  while(at<(int)raw.length()&&options.size()<32){int end=raw.indexOf('\n',at);if(end<0)end=raw.length();String line=raw.substring(at,end);at=end+1;
    int bar=line.indexOf('|');if(bar<=0)continue;
    String value=line.substring(0,bar);value.trim();if(!value.length()||value.length()>=64)continue;
    if(m->settingIsEntity){if(!validEntity(value.c_str())||!value.startsWith(m->settingIntegration+"."))continue;}
    else if(!validConfig(value))continue;
    String label=line.substring(bar+1);label.trim();JsonObject o=options.add<JsonObject>();o["value"]=value;o["label"]=label.length()?label:value;
  }
  serializeJson(doc,json);return true;
}
void nativeWidgets(JsonArray registry) {for(auto* m:slots) if(m) m->appendWidgets(registry);}
namespace {
struct NativeStatusAllocator : ArduinoJson::Allocator {
  void* allocate(size_t n) override {return heap_caps_malloc(n,MALLOC_CAP_SPIRAM);}
  void deallocate(void* p) override {heap_caps_free(p);}
  void* reallocate(void* p,size_t n) override {return heap_caps_realloc(p,n,MALLOC_CAP_SPIRAM);}
};
NativeStatusAllocator statusAllocator;
JsonDocument cachedInstalled(&statusAllocator);
uint32_t cachedStorageRevision=0;
}
bool nativeAttributeDiagnostics(const String& id,String& out){
  auto* m=find(id);if(!m||!m->running)return false;
  JsonDocument doc(&statusAllocator);
  doc["id"]=id;JsonArray cache=doc["attribute_cache"].to<JsonArray>();
  for(const auto& e:m->selections)for(const auto& p:m->attributes){
    HaAttributeRequest request{};
    strlcpy(request.entity,e.c_str(),sizeof(request.entity));strlcpy(request.attribute,p.attribute.c_str(),sizeof(request.attribute));
    strlcpy(request.member,p.member.c_str(),sizeof(request.member));request.array=p.array;request.textLimit=p.textLimit;
    haAttributeStatus(request,cache.add<JsonObject>());
  }
  if(doc.overflowed()||!out.reserve(measureJson(doc)))return false;
  serializeJson(doc,out);return out.length()==measureJson(doc);
}
uint32_t nativeStorageRevision(){return storageRevision;}
bool nativeIsRunning(const String& id){return find(id)!=nullptr;}
bool nativeReadInstalledInventory(JsonArray out){
  if(!deckFsReady()||out.isNull())return false;
  if(LittleFS.exists(DIR)){File dir=LittleFS.open(DIR,"r");if(!dir||!dir.isDirectory())return false;}
  auto ids=installedIds();
  for(const auto& key:ids){
    File file=LittleFS.open(pathFor(key),"r");if(!file)return false;
    JsonObject item=out.add<JsonObject>();if(item.isNull())return false;
    item["installed_id"]=key;item["bytes"]=file.size();
    size_t offsets[3],lengths[3];item["custom_page"]=webAssetLayout(file,offsets,lengths);
    file.close();
    const Settings settings=readSettings(key);
    item["autostart"]=settings.autostart;item["saved_config"]=settings.config;
    if(!item["installed_id"].is<const char*>()||!item["bytes"].is<size_t>()||
       !item["saved_config"].is<const char*>())return false;
  }
  return true;
}
void nativeCacheInstalledInventory(JsonArrayConst inventory,uint32_t revision){
  if(revision!=storageRevision)return;
  cachedStorageRevision=0;cachedInstalled.clear();
  if(cachedInstalled.set(inventory)&&!cachedInstalled.overflowed()){
    cachedStorageRevision=revision;
    if(bootChecked){
      std::vector<String> ids;for(JsonObjectConst item:inventory)ids.emplace_back(item["installed_id"]|"");
      if(ids!=bootInstalled){bootInstalled=std::move(ids);++rev;}
    }
  }
}
String nativeStatus() {
  JsonDocument d(&statusAllocator);d["abi"]=TACTULA_NATIVE_ABI;d["capacity"]=NATIVE_MODULE_CAPACITY;d["menu_revision"]=menuRevision;
  d["autostart_recovery"]=bootBlocked; d["autostart_pending"]=bootChecked&&!bootBlocked&&!bootFinished;
  JsonArray list=d["modules"].to<JsonArray>();
  if(!deckFsReady()){cachedStorageRevision=0;cachedInstalled.clear();}
  else if(cachedStorageRevision!=storageRevision){
    cachedInstalled.clear();
    if(!nativeReadInstalledInventory(cachedInstalled.to<JsonArray>())||cachedInstalled.overflowed())return String();
    cachedStorageRevision=storageRevision;
  }
  auto ids=cachedInstalled.as<JsonArrayConst>();
  size_t running=0;
  for(auto* m:slots) if(m) ++running;
  for(JsonObjectConst stored:ids) {
    String key=stored["installed_id"]|"";
    JsonObject item=list.add<JsonObject>();item["installed_id"]=key;item["running"]=false;
    item["bytes"]=stored["bytes"];
    const bool autostart=stored["autostart"]|false;
    const char* savedConfig=stored["saved_config"]|"";
    if(auto* m=find(key)){
      m->status(item);
      item["connections"].set(m->connections.as<JsonVariantConst>());
      if(m->menuTitle.length()){
        JsonObject menu=item["menu"].to<JsonObject>();menu["section"]=m->menuSection;menu["title"]=m->menuTitle;
        JsonArray fields=menu["fields"].to<JsonArray>();
        for(const auto& f:m->fields){JsonObject o=fields.add<JsonObject>();o["key"]=f.key;o["label"]=f.label;o["kind"]=f.kind;o["default"]=f.initial;o["options"]=f.options;o["min"]=f.minimum;o["max"]=f.maximum;o["per_device"]=f.perDevice;o["card"]=f.card;}
        JsonArray cards=menu["cards"].to<JsonArray>();for(const auto& c:m->cards){JsonObject o=cards.add<JsonObject>();o["key"]=c.key;o["title"]=c.title;o["help"]=c.help;}
        menu["values"].set(m->fieldValues.as<JsonVariantConst>());
        for(JsonPair scope:menu["values"].as<JsonObject>())for(const auto& f:m->fields)if(f.kind=="password")scope.value().as<JsonObject>().remove(f.key);
        menu["device_selector"]=m->selectionLimit>0;
        menu["entity_policy"]=m->entityPolicy;
        menu["custom_page"]=stored["custom_page"]|false;
      }
    }
    item["autostart"]=autostart;item["saved_config"]=savedConfig;
    if(!find(key)) item["config"]=savedConfig;
    for(const auto& e:startErrors) if(e.id==key) item["last_error"]=e.message;
  }
  d["installed_count"]=ids.size();d["running_count"]=running;d["running"]=running>0;
  if(ids.size()==1) if(auto* m=find(String(ids[0]["installed_id"]|""))) m->status(d.as<JsonObject>());
  d["internal_free"]=heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT);
  d["psram_free"]=heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  d["max_elf_bytes"]=NATIVE_MAX_ELF_BYTES;
  d["psram_largest_block"]=heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
  d["min_psram_reserve"]=NATIVE_MIN_PSRAM_RESERVE;
  String out;if(d.overflowed()||!out.reserve(measureJson(d)))return String();
  serializeJson(d,out);return out.length()==measureJson(d)?out:String();
}
}
#endif
