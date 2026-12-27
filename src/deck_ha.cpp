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
#include <memory>
#include <mbedtls/base64.h>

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
  uint32_t requestedAt=0;
  bool received=false;
  bool fresh=false; // initial full state seen on this connection
};
std::vector<Entry> s_store;
uint32_t s_linkChangedAt=0;
std::vector<String> s_wanted;
std::vector<String> s_dashboardWanted, s_audioWanted;
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
std::vector<String> s_moduleWanted;
std::vector<String> s_projectionOnly; // guarded by s_lock, independent of cache allocation
#endif
uint32_t s_wantedGen = 1;
uint32_t s_version = 1;
struct Call {
  String domain, service, target, data;
  uint32_t tracking;
  uint32_t due=0;
  bool native=false,deferred=false;
  uint16_t refreshMs=0;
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
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
RawId* s_nativeRaw=nullptr;
size_t s_nativeRawCount=0;
#endif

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
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
bool sendJson(JsonDocument& doc);
bool historyEpoch(const char* s, time_t& epoch);
constexpr unsigned FORECAST_SLOTS=4, FORECAST_POINTS=8;
constexpr uint32_t FORECAST_TTL=15*60*1000, FORECAST_RETRY=60*1000, FORECAST_TIMEOUT=15000;
struct ForecastSlot {
  char entity[64]; bool daily,requested,valid,failed;
  uint32_t id,attempt,lastUse,updated;
  unsigned count;
  HaForecastPoint points[FORECAST_POINTS];
};
// RSS cache is allocated only when a subscribed sensor actually provides entries.
constexpr unsigned NEWS_SLOTS=4, NEWS_POINTS=10;
struct NewsSlot { char entity[72]; unsigned count; uint32_t used; HaNewsPoint points[NEWS_POINTS]; };
NewsSlot* s_news=nullptr; // PSRAM, guarded by s_lock
NewsSlot* newsFind(const char* entity) {
  if(!s_news)return nullptr;
  for(unsigned i=0;i<NEWS_SLOTS;++i)if(!strcmp(s_news[i].entity,entity))return &s_news[i];
  return nullptr;
}
void newsClear(const char* entity){if(auto* s=newsFind(entity))memset(s,0,sizeof(*s));}
void newsText(char* dst,size_t cap,const char* src){
  size_t n=strlcpy(dst,src?src:"",cap);
  if(n>=cap){size_t cut=cap-1;while(cut&&((unsigned char)src[cut]&0xc0)==0x80)--cut;dst[cut]=0;}
}
void newsUpdate(const char* entity,JsonObjectConst attrs,bool full){
  if(strncmp(entity,"sensor.",7))return;
  if(full)newsClear(entity);
  if(!attrs.containsKey("entries"))return;
  JsonArrayConst rows=attrs["entries"].as<JsonArrayConst>();
  if(rows.isNull()){newsClear(entity);return;}
  if(!s_news)s_news=static_cast<NewsSlot*>(heap_caps_calloc(NEWS_SLOTS,sizeof(NewsSlot),MALLOC_CAP_SPIRAM));
  if(!s_news)return;
  auto* slot=newsFind(entity);
  if(!slot){
    slot=&s_news[0];
    for(unsigned i=0;i<NEWS_SLOTS;++i){
      if(!s_news[i].entity[0]){slot=&s_news[i];break;}
      if(uint32_t(millis()-s_news[i].used)>uint32_t(millis()-slot->used))slot=&s_news[i];
    }
  }
  memset(slot,0,sizeof(*slot));strlcpy(slot->entity,entity,sizeof(slot->entity));slot->used=millis();
  for(JsonObjectConst row:rows){
    if(slot->count==NEWS_POINTS)break;
    const char* title=row["title"]|"";
    if(!*title)continue;
    auto& point=slot->points[slot->count++];
    newsText(point.title,sizeof(point.title),title);
    newsText(point.summary,sizeof(point.summary),row["summary"]|"");
    newsText(point.published,sizeof(point.published),row["published"]|"");
  }
}
// Generic, opt-in attribute projections. Host owns bounded snapshots; no
// ArduinoJson objects or borrowed pointers cross the native extension ABI.
constexpr unsigned ATTRIBUTE_ROWS=50, ATTRIBUTE_TEXT_MAX=512;
// At most 2048 Unicode characters of row text per template, then base64
// encodes UTF-8 JSON. Even four-byte characters fit below the 15 KiB frame cap.
unsigned attributePageSize(const HaAttributeRequest& r){
  return r.array?std::min(ATTRIBUTE_ROWS,2048u/std::max(1u,unsigned(r.textLimit))):1u;
}
struct AttributeSlot {
  HaAttributeRequest request;
  unsigned count;
  bool valid,projected,received;
  uint32_t pages,requestedAt;
  char* values[ATTRIBUTE_ROWS]; // each value allocated on demand in PSRAM
};
struct AttributeSubscription {uint32_t id;uint16_t offset,index;};
std::vector<AttributeSubscription> s_attributeSubs; // HA worker only
std::vector<HaAttributeRequest> s_projectionRequests; // worker snapshot
AttributeSlot* s_attributes=nullptr;size_t s_attributeCount=0; // PSRAM, s_lock
void attributeDrop(AttributeSlot& slot,unsigned index){
  heap_caps_free(slot.values[index]);slot.values[index]=nullptr;
}
void attributeClear(AttributeSlot& slot){
  for(unsigned i=0;i<ATTRIBUTE_ROWS;++i)attributeDrop(slot,i);
  slot.valid=false;slot.count=0;slot.pages=0;
}
bool attributeText(JsonVariantConst v,char* out,size_t cap){
  if(v.is<const char*>()){newsText(out,cap,v.as<const char*>());return true;}
  if(v.is<bool>()||v.is<int64_t>()||v.is<uint64_t>()||v.is<double>()){
    if(measureJson(v)>=cap)return false;
    return serializeJson(v,out,cap)>0;
  }
  return false;
}
void attributeSet(AttributeSlot& slot,unsigned index,JsonVariantConst value){
  char text[ATTRIBUTE_TEXT_MAX+1];
  if(!attributeText(value,text,std::min(sizeof(text),size_t(slot.request.textLimit)+1))){
    attributeDrop(slot,index);return;
  }
  const size_t bytes=strlen(text)+1;
  if(slot.values[index]&&!strcmp(slot.values[index],text))return;
  auto* p=static_cast<char*>(heap_caps_realloc(slot.values[index],bytes,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!p){attributeDrop(slot,index);debugSerial.println("HA: projected value PSRAM allocation failed");return;}
  memcpy(p,text,bytes);slot.values[index]=p;
}
void attributeUpdate(const char* entity,JsonObjectConst attrs,bool full){
  for(size_t i=0;i<s_attributeCount;++i){
    auto& slot=s_attributes[i];const auto& r=slot.request;
    if(strcmp(r.entity,entity)||slot.projected)continue;
    if(std::find(s_projectionOnly.begin(),s_projectionOnly.end(),String(entity))!=s_projectionOnly.end())continue;
    if(full){attributeClear(slot);slot.received=true;}
    if(!attrs.containsKey(r.attribute))continue;
    attributeClear(slot);slot.received=true;
    JsonVariantConst value=attrs[r.attribute];
    if(r.array){
      JsonArrayConst rows=value.as<JsonArrayConst>();if(rows.isNull())continue;
      slot.valid=true;
      for(JsonVariantConst row:rows){
        if(slot.count==ATTRIBUTE_ROWS)break;
        attributeSet(slot,slot.count++,r.member[0]?row[r.member]:row);
      }
    }else{
      attributeSet(slot,0,value);
      slot.valid=slot.values[0]!=nullptr;slot.count=slot.valid?1:0;
    }
  }
}
// Base64 makes the outer HA JSON frame size predictable (no double escaping).
// Control characters are replaced before encoding; no unbounded RSS metadata.
String attributeTemplate(const HaAttributeRequest& r,unsigned offset){
  String tmpl="{% set v = state_attr('"+String(r.entity)+"','"+String(r.attribute)+"') %}";
  const String item="{% set item = ";
  tmpl+="{% set ns = namespace(rows=[],total=0) %}";
  const String limit=String(r.textLimit);
  const String bounded="[(item|regex_replace('[\\\\x00-\\\\x1f]',' '))[:"+limit+"] if item is string else (item|to_json)[:"+limit+"] if item is number or item is boolean else none]";
  if(r.array){
    tmpl+="{% if v is sequence and v is not string and v is not mapping %}{% set ns.total = [v|length,"+String(ATTRIBUTE_ROWS)+"]|min %}{% for row in v["+String(offset)+":"+String(std::min(ATTRIBUTE_ROWS,offset+attributePageSize(r)))+"] %}";
    tmpl+=item;
    if(r.member[0])tmpl+="row.get('"+String(r.member)+"') if row is mapping else none";
    else tmpl+="row";
    tmpl+=" %}{% set ns.rows = ns.rows + "+bounded+" %}{% endfor %}{% else %}{% set ns.rows = none %}{% endif %}";
  }else{
    tmpl+=item+"v %}{% set ns.rows = "+bounded+" %}{% set ns.total = 1 %}";
  }
  const String e="'"+String(r.entity)+"'";
  // Bound metadata by the same UTF-8/escaping rules as rows. No template
  // truncation leeway or control-character expansion may inflate a page.
  const String clean="|regex_replace('[\\\\x00-\\\\x1f]',' ')";
  auto meta=[&](const char* attr,unsigned limit){
    return "((state_attr("+e+",'"+String(attr)+"') or '')|string"+clean+")[:"+String(limit)+"]";
  };
  tmpl+="tactula64:{{ {'state':(states("+e+")"+clean+")[:128], 'name':"+meta("friendly_name",128)+", 'unit':"+meta("unit_of_measurement",64)+", 'icon':"+meta("icon",64)+", 'device_class':"+meta("device_class",64)+", 'total':ns.total,'rows':ns.rows} | to_json(ensure_ascii=False) | base64_encode }}";
  return tmpl;
}
Entry* findEntry(const char* id);
bool attributeProjectionEvent(uint32_t id,JsonObjectConst event){
  auto it=std::find_if(s_attributeSubs.begin(),s_attributeSubs.end(),[&](const AttributeSubscription& s){return s.id==id;});
  if(it==s_attributeSubs.end())return false;
  if(it->index>=s_projectionRequests.size())return true;
  const auto& request=s_projectionRequests[it->index];
  const char* result=event["result"]|"";
  if(strncmp(result,"tactula64:",10)){debugSerial.printf("HA: invalid projection result id=%u\n",(unsigned)id);return true;}
  const size_t encoded=strlen(result+10);
  if(!encoded||encoded>14500){debugSerial.printf("HA: rejected projection bytes=%u\n",(unsigned)encoded);return true;}
  const size_t capacity=encoded/4*3+3;
  std::unique_ptr<uint8_t,decltype(&heap_caps_free)> buffer(
    static_cast<uint8_t*>(heap_caps_malloc(capacity,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)),heap_caps_free);
  size_t decoded=0;
  if(!buffer||mbedtls_base64_decode(buffer.get(),capacity,&decoded,reinterpret_cast<const unsigned char*>(result+10),encoded)!=0){
    debugSerial.printf("HA: projection decode failed id=%u\n",(unsigned)id);return true;
  }
  JsonDocument parsed(psram());
  if(deserializeJson(parsed,static_cast<const uint8_t*>(buffer.get()),decoded)||parsed.overflowed()||!parsed.is<JsonObject>()){
    debugSerial.printf("HA: projection JSON failed id=%u\n",(unsigned)id);return true;
  }
  Lock g;
  for(size_t i=0;i<s_attributeCount;++i){
    auto& slot=s_attributes[i];if(!(slot.request==request))continue;
    slot.projected=true;slot.received=true;
    JsonArrayConst rows=parsed["rows"].as<JsonArrayConst>();
    if(rows.isNull())attributeClear(slot);
    else{
      const unsigned total=std::min(request.array?ATTRIBUTE_ROWS:1u,parsed["total"]|0u);
      for(unsigned j=total;j<slot.count;++j)attributeDrop(slot,j);
      slot.count=total;slot.valid=true;
      unsigned j=it->offset;
      const unsigned end=std::min(total,j+attributePageSize(request));
      for(JsonVariantConst row:rows){if(j>=end)break;attributeSet(slot,j++,row);}
      while(j<end)attributeDrop(slot,j++);
      slot.pages|=1u<<(it->offset/attributePageSize(request));
      if(!request.array&&!slot.values[0])attributeClear(slot);
    }
    if(auto* en=findEntry(slot.request.entity)){
      if(std::find(s_projectionOnly.begin(),s_projectionOnly.end(),String(slot.request.entity))!=s_projectionOnly.end()){
        en->e.state=parsed["state"]|"unknown";
        en->e.name=parsed["name"]|"";
        en->e.unit=parsed["unit"]|"";
        en->e.icon=parsed["icon"]|"";
        en->e.deviceClass=parsed["device_class"]|"";
        en->e.known=en->e.state.length()>0&&en->e.state!="unknown"&&en->e.state!="unavailable";
      }
      en->received=true;++en->e.version;
    }
    ++s_version;
    break;
  }
  return true;
}
void attributeRemove(const char* entity,const char* name=nullptr){
  for(size_t i=0;i<s_attributeCount;++i)
    if(!strcmp(s_attributes[i].request.entity,entity)&&(!name||!strcmp(s_attributes[i].request.attribute,name)))attributeClear(s_attributes[i]);
}
ForecastSlot* s_forecasts=nullptr; // PSRAM, protected by s_lock
void forecastReset(){Lock g;if(s_forecasts)memset(s_forecasts,0,sizeof(ForecastSlot)*FORECAST_SLOTS);}
void forecastReply(uint32_t id,bool ok,JsonDocument& doc) {
  Lock g;if(!s_forecasts)return;
  for(unsigned i=0;i<FORECAST_SLOTS;++i){
    auto& f=s_forecasts[i];if(!id||f.id!=id)continue;
    f.id=0;f.requested=false;
    JsonArrayConst rows=doc["result"]["response"][f.entity]["forecast"].as<JsonArrayConst>();
    if(!ok||rows.isNull()){
      f.failed=true;
      debugSerial.printf("HA forecast %s %s failed: %s (cached=%u)\n",f.entity,f.daily?"daily":"hourly",
        ok?"missing forecast response":(const char*)(doc["error"]["message"]|"service failed"),(unsigned)f.count);
      return; // A failed refresh must not erase a previously valid forecast.
    }
    f.count=0;
    for(JsonObjectConst row:rows){
      if(f.count>=FORECAST_POINTS)break;
      const char* dt=row["datetime"]|"";
      if(!*dt)continue;
      auto& p=f.points[f.count++];memset(&p,0,sizeof(p));
      strlcpy(p.datetime,dt,sizeof(p.datetime));
      strlcpy(p.condition,row["condition"]|"",sizeof(p.condition));
      auto number=[&](const char* key,char* dst,size_t cap){
        if(row[key].is<float>()){
          const float v=row[key].as<float>();
          if(isfinite(v))snprintf(dst,cap,"%.0f",(double)v);
        }
      };
      number("temperature",p.temperature,sizeof(p.temperature));
      number("templow",p.low,sizeof(p.low));
      number("precipitation_probability",p.rain,sizeof(p.rain));
    }
    f.valid=true;f.failed=false;f.updated=millis();
    debugSerial.printf("HA forecast %s %s: %u cached entries\n",f.entity,f.daily?"daily":"hourly",(unsigned)f.count);return;
  }
}
void forecastStep(){
  uint32_t now=millis(),id=0;char entity[64]{};bool daily=false;
  {
    Lock g;if(!s_forecasts)return;
    for(unsigned i=0;i<FORECAST_SLOTS;++i){
      auto& f=s_forecasts[i];
      if(f.id&&now-f.attempt>=FORECAST_TIMEOUT){debugSerial.printf("HA forecast %s %s timed out\n",f.entity,f.daily?"daily":"hourly");f.id=0;f.requested=false;f.failed=true;}
    }
    // One in-flight forecast request globally.
    for(unsigned i=0;i<FORECAST_SLOTS;++i)if(s_forecasts[i].id)return;
    for(unsigned i=0;i<FORECAST_SLOTS;++i){
      auto& f=s_forecasts[i];if(!f.requested)continue;
      f.requested=false;f.id=id=s_nextId++;f.attempt=now;
      strlcpy(entity,f.entity,sizeof(entity));daily=f.daily;break;
    }
  }
  if(!id)return;
  debugSerial.printf("HA forecast request %s %s id=%u\n",entity,daily?"daily":"hourly",(unsigned)id);
  JsonDocument d(psram());d["id"]=id;d["type"]="call_service";d["domain"]="weather";
  d["service"]="get_forecasts";d["target"]["entity_id"]=entity;
  d["service_data"]["type"]=daily?"daily":"hourly";d["return_response"]=true;
  if(!sendJson(d)){JsonDocument empty;forecastReply(id,false,empty);}
}
bool forecastIsReply(uint32_t id){
  Lock g;if(!s_forecasts||!id)return false;
  for(unsigned i=0;i<FORECAST_SLOTS;++i)if(s_forecasts[i].id==id)return true;
  return false;
}
#endif
struct FullSubscription {uint32_t id;std::vector<String> entities;};
std::vector<FullSubscription> s_fullSubs; // HA task owns subscriptions
std::vector<String> s_mediaRegistryQueried;
std::vector<uint32_t> s_mediaRegistryIds;
struct Pending {
  uint32_t id;
  String entity;
  uint32_t tracking;
  bool native=false, climateTrace=false;
  uint32_t sentAt=0;
  uint16_t refreshMs=0;
};
std::vector<Pending> s_pending;
struct EntityRefresh { String entity; uint32_t due; };
std::vector<EntityRefresh> s_entityRefreshes; // HA worker only, bounded to 16

void cancelEntityRefresh(const String& entity) {
  s_entityRefreshes.erase(std::remove_if(s_entityRefreshes.begin(),s_entityRefreshes.end(),
    [&](const EntityRefresh& r){return r.entity==entity;}),s_entityRefreshes.end());
}
void scheduleEntityRefresh(const Pending& p) {
  if(!p.refreshMs||!p.entity.length())return;
  for(const auto& newer:s_pending)
    if(newer.entity==p.entity&&int32_t(newer.id-p.id)>0)return;
  cancelEntityRefresh(p.entity);
  if(s_entityRefreshes.size()<16)s_entityRefreshes.push_back({p.entity,millis()+p.refreshMs});
}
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
  if(s_link!=l)s_linkChangedAt=millis();
  s_link = l;
  if(l!=HA_CONNECTED)for(auto& entry:s_store)entry.fresh=false;
  if(connected)for(auto& entry:s_store)if(!entry.received)entry.requestedAt=millis();
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  if(l!=HA_CONNECTED)for(size_t i=0;i<s_attributeCount;++i){attributeClear(s_attributes[i]);s_attributes[i].projected=false;s_attributes[i].received=false;}
  if(connected)for(size_t i=0;i<s_attributeCount;++i)s_attributes[i].requestedAt=millis();
#endif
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

// Trace only relevant climate transitions, not the HA token or unrelated
// state payloads. Compare initial and diff events against service results.
void traceClimateState(const char* id,const HaEntity& e,const char* kind) {
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  if(!strncmp(id,"climate.",8))
    debugSerial.printf("HA climate state t=%lu entity=%s event=%s version=%lu mode=%s target=%.4g current=%.4g action=%s\n",
      (unsigned long)millis(),id,kind,(unsigned long)e.version,e.state.c_str(),
      (double)e.target,(double)e.current,e.hvacAction.c_str());
#else
  (void)id;(void)e;(void)kind;
#endif
}

// subscribe_entities event: "a" = full states, "c" = diffs, "r" = removed.
void applyEvent(JsonObjectConst ev) {
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  // Host callback only; never call module text from the HA worker.
  for(JsonPairConst kv:ev["a"].as<JsonObjectConst>()) nativeHaRawEvent(kv.key().c_str(),kv.value().as<JsonObjectConst>(),true);
  for(JsonPairConst kv:ev["c"].as<JsonObjectConst>()) nativeHaRawEvent(kv.key().c_str(),kv.value().as<JsonObjectConst>(),false);
  for(JsonVariantConst r:ev["r"].as<JsonArrayConst>()) nativeHaRawEvent(r|"",JsonObjectConst(),true);
#endif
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
    en->received=true;en->fresh=true;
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
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    newsUpdate(kv.key().c_str(),kv.value()["a"].as<JsonObjectConst>(),true);
    attributeUpdate(kv.key().c_str(),kv.value()["a"].as<JsonObjectConst>(),true);
#endif
    entityFromAttrs(e, kv.value()["a"].as<JsonObjectConst>(),
                    !strncmp(kv.key().c_str(), "weather.", 8));
    e.version++;
    traceClimateState(kv.key().c_str(),e,"initial");
    changed = true;
  }
  for (JsonPairConst kv : ev["c"].as<JsonObjectConst>()) {
    Entry* en = findEntry(kv.key().c_str());
    if (!en) continue;
    en->received=true;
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
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
      newsUpdate(kv.key().c_str(),plus["a"].as<JsonObjectConst>(),false);
      attributeUpdate(kv.key().c_str(),plus["a"].as<JsonObjectConst>(),false);
#endif
      entityFromAttrs(e, plus["a"].as<JsonObjectConst>(),
                      !strncmp(kv.key().c_str(), "weather.", 8));
    }
    for (JsonVariantConst k : kv.value()["-"]["a"].as<JsonArrayConst>()) {
      const char* key = k | "";
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
      if(!strcmp(key,"entries"))newsClear(kv.key().c_str());
      attributeRemove(kv.key().c_str(),key);
#endif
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
    if(!plus["s"].isNull()||!plus["a"]["temperature"].isNull()||
       !plus["a"]["current_temperature"].isNull()||!plus["a"]["hvac_action"].isNull()||
       !kv.value()["-"]["a"].isNull())
      traceClimateState(kv.key().c_str(),e,"diff");
    changed = true;
  }
  for (JsonVariantConst r : ev["r"].as<JsonArrayConst>()) {
    Entry* en = findEntry(r | "");
    if (!en) continue;
    en->received=true;en->fresh=false;en->e.known = false;
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    newsClear(r|"");attributeRemove(r|"");
#endif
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
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  forecastReset();
#endif
  Lock g;
  for (const Pending& p : s_pending) {
    finishCall(p.tracking, p.entity, false);
    s_failures.push_back({p.entity, message});
  }
  s_pending.clear();
  s_entityRefreshes.clear();
  for (const Call& c : s_calls) {
    finishCall(c.tracking, c.target, false);
    s_failures.push_back({c.target, message});
  }
  s_calls.clear();
}

void regFinish(bool ok, const char* err);
void regReply(bool ok, JsonDocument& doc);
void regStep();

size_t s_lastFrameBytes=0;
void handleText(const uint8_t* payload, size_t len) {
  s_lastFrameBytes=len;
  if(len>=8192)debugSerial.printf("HA: received large frame bytes=%u\n",(unsigned)len);
  JsonDocument doc(psram());
  auto error=deserializeJson(doc, payload, len);
  if(error){debugSerial.printf("HA: frame parse error bytes=%u: %s\n",(unsigned)len,error.c_str());return;}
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
    s_fullSubs.clear();s_mediaRegistryQueried.clear();
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    s_attributeSubs.clear();s_projectionRequests.clear();
#endif
    setLink(HA_CONNECTED);
    debugSerial.printf("HA: connected, Home Assistant %s\n", (const char*)(doc["ha_version"] | "?"));
  } else if (!strcmp(type, "auth_invalid")) {
    setLink(HA_AUTH_FAILED, String("token rejected: ") + (const char*)(doc["message"] | ""));
    debugSerial.println("HA: authentication failed, waiting for new settings");
    s_ws.disconnect();
  } else if (!strcmp(type, "event")) {
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    if(attributeProjectionEvent(doc["id"]|0u,doc["event"].as<JsonObjectConst>()))return;
#endif
    applyEvent(doc["event"].as<JsonObjectConst>());
  } else if (!strcmp(type, "result")) {
    const uint32_t id = doc["id"] | 0;
    const bool ok = doc["success"] | false;
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    if(forecastIsReply(id)){forecastReply(id,ok,doc);return;}
#endif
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
      if(s_pending[i].climateTrace)
        debugSerial.printf("HA climate result t=%lu id=%u entity=%s ok=%d elapsed=%lu ms context=%s\n",
          (unsigned long)millis(),(unsigned)id,s_pending[i].entity.c_str(),ok?1:0,
          (unsigned long)(millis()-s_pending[i].sentAt),(const char*)(doc["result"]["context"]["id"]|"-"));
      if(s_pending[i].native)
        debugSerial.printf("HA native result id=%u entity=%s ok=%d%s%s\n",(unsigned)id,
          s_pending[i].entity.c_str(),ok?1:0,ok?"":" error=",ok?"":(const char*)(doc["error"]["message"]|"service call failed"));
      {
        Lock g;
        finishCall(s_pending[i].tracking, s_pending[i].entity, ok);
        if (!ok)
          s_failures.push_back({s_pending[i].entity, (const char*)(doc["error"]["message"] | "service call failed")});
      }
      if(ok)scheduleEntityRefresh(s_pending[i]);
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
      debugSerial.printf("HA: websocket disconnected last_frame=%u bytes free_internal=%u free_psram=%u\n",(unsigned)s_lastFrameBytes,(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),(unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
      HaLink l;
      {
        Lock g;
        l = s_link;
      }
      if (l != HA_AUTH_FAILED) setLink(s_everConnected ? HA_CONNECTING : HA_UNREACHABLE,
                                       s_everConnected ? String() : String("no answer from Home Assistant"));
      s_subscribedGen = 0;
      s_fullSubs.clear();s_mediaRegistryQueried.clear();
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
      s_attributeSubs.clear();s_projectionRequests.clear();
#endif
      s_mediaRegistryIds.clear();
      if (s_reg) regFinish(false, "connection to Home Assistant lost");
      // Never replay an uncertain call after a reconnect: report it instead.
      failPending("connection to Home Assistant lost");
      break;
    }
    case WStype_ERROR:
      debugSerial.printf("HA: websocket error bytes=%u\n",(unsigned)length);break;
    case WStype_TEXT:
      handleText(payload, length);
      break;
    default:
      break;
  }
}

uint32_t subscribeEntities(const char* const* ids, size_t count) {
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  {Lock g;for(size_t i=0;i<count;++i)
    if(std::find(s_projectionOnly.begin(),s_projectionOnly.end(),String(ids[i]))!=s_projectionOnly.end()){
      debugSerial.printf("HA: blocked full subscription to projected sensor %s\n",ids[i]);return 0;
    }}
#endif
  JsonDocument d(psram());
  const uint32_t id = s_nextId++;
  d["id"] = id;
  d["type"] = "subscribe_entities";
  JsonArray batch = d["entity_ids"].to<JsonArray>();
  for (size_t i = 0; i < count; ++i) batch.add(ids[i]);
  // A missing entity_ids filter subscribes to every entity on the server.
  if (d.overflowed() || batch.size() != count || !count) return 0;
  for(size_t i=0;i<count;++i)debugSerial.printf("HA: full subscription id=%u entity=%s\n",(unsigned)id,ids[i]);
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
  std::vector<String> wanted, projected, projectionOnly;
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  std::vector<HaAttributeRequest> projections;
#endif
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
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    projectionOnly=s_projectionOnly;
    for(size_t i=0;i<s_nativeRawCount;++i) wanted.emplace_back(s_nativeRaw[i].id);
    for(size_t i=0;i<s_attributeCount;++i){
      projections.push_back(s_attributes[i].request);
      String entity=s_attributes[i].request.entity;
      if(std::find(projected.begin(),projected.end(),entity)==projected.end())projected.push_back(entity);
      if(s_attributes[i].request.array&&entity.startsWith("sensor.")&&std::find(projectionOnly.begin(),projectionOnly.end(),entity)==projectionOnly.end())projectionOnly.push_back(entity);
    }
    std::sort(wanted.begin(),wanted.end());
    wanted.erase(std::unique(wanted.begin(),wanted.end()),wanted.end());
#endif
    gen = s_wantedGen;
  }
  std::vector<String> normal, isolated;
  for(const String& entity:wanted){
    if(std::find(projectionOnly.begin(),projectionOnly.end(),entity)!=projectionOnly.end())continue;
    if(std::find(projected.begin(),projected.end(),entity)!=projected.end())isolated.push_back(entity);
    else normal.push_back(entity);
  }
  for(const String& entity:projected)
    if(std::find(projectionOnly.begin(),projectionOnly.end(),entity)==projectionOnly.end()&&
       std::find(isolated.begin(),isolated.end(),entity)==isolated.end())isolated.push_back(entity);
  for(size_t i=0;i<rawCount;++i){
    String entity(raw[i].id);
    if(std::find(projectionOnly.begin(),projectionOnly.end(),entity)==projectionOnly.end()&&
       std::find(isolated.begin(),isolated.end(),entity)==isolated.end()&&
       std::find(normal.begin(),normal.end(),entity)==normal.end())normal.push_back(entity);
  }
  heap_caps_free(raw);
  // Retain complete unchanged batches. Only tear down a batch if an entity
  // was removed or needs isolation; never retain a full projected sensor.
  unsigned kept=0,removed=0,added=0;
  auto contains=[](const std::vector<String>& v,const String& id){return std::find(v.begin(),v.end(),id)!=v.end();};
  for(size_t i=0;i<s_fullSubs.size();){
    const auto& sub=s_fullSubs[i];
    bool keep=!sub.entities.empty();
    for(const auto& id:sub.entities)
      if(!contains(normal,id)&&!(sub.entities.size()==1&&contains(isolated,id)))keep=false;
    if(keep){++kept;++i;continue;}
    if(!unsubscribeEntities(sub.id)){s_ws.disconnect();return;}
    s_fullSubs.erase(s_fullSubs.begin()+i);++removed;
  }
  auto covered=[&](const String& id){
    for(const auto& sub:s_fullSubs)if(contains(sub.entities,id))return true;
    return false;
  };
  auto addBatch=[&](std::vector<String> batch){
    const char* ptrs[SUB_BATCH];
    for(size_t i=0;i<batch.size();++i)ptrs[i]=batch[i].c_str();
    const uint32_t sub=subscribeEntities(ptrs,batch.size());
    if(!sub)return false;
    s_fullSubs.push_back({sub,std::move(batch)});++added;return true;
  };
  for(const String& id:isolated)if(!covered(id)&&!addBatch({id})){s_ws.disconnect();return;}
  std::vector<String> batch;
  for(const String& id:normal)if(!covered(id)){
    batch.push_back(id);
    if(batch.size()==SUB_BATCH){if(!addBatch(std::move(batch))){s_ws.disconnect();return;}batch.clear();}
  }
  if(!batch.empty()&&!addBatch(std::move(batch))){s_ws.disconnect();return;}
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
  // Match pages by request identity, not the request's position in the
  // snapshot. Existing templates keep their subscription IDs and data.
  for(size_t i=0;i<s_attributeSubs.size();){
    auto& sub=s_attributeSubs[i];
    auto found=projections.end();
    if(sub.index<s_projectionRequests.size())found=std::find(projections.begin(),projections.end(),s_projectionRequests[sub.index]);
    if(found==projections.end()){
      if(!unsubscribeEntities(sub.id)){s_ws.disconnect();return;}
      s_attributeSubs.erase(s_attributeSubs.begin()+i);continue;
    }
    sub.index=uint16_t(found-projections.begin());++i;
  }
  s_projectionRequests=std::move(projections);
  for(size_t i=0;i<s_projectionRequests.size();++i){
    const auto& request=s_projectionRequests[i];
    const unsigned step=attributePageSize(request),limit=request.array?ATTRIBUTE_ROWS:1u;
    for(unsigned offset=0;offset<limit;offset+=step){
      const auto existing=std::find_if(s_attributeSubs.begin(),s_attributeSubs.end(),[&](const AttributeSubscription& sub){return sub.index==i&&sub.offset==offset;});
      if(existing!=s_attributeSubs.end())continue;
      JsonDocument d(psram());const uint32_t id=s_nextId++;
      d["id"]=id;d["type"]="render_template";d["template"]=attributeTemplate(request,offset);
      if(d.overflowed()||!sendJson(d)){debugSerial.println("HA: projection subscribe failed");s_ws.disconnect();return;}
      s_attributeSubs.push_back({id,(uint16_t)offset,(uint16_t)i});
    }
  }
  debugSerial.printf("HA: subscriptions kept=%u removed=%u added=%u projected_sensors=%u template_pages=%u\n",kept,removed,added,(unsigned)projectionOnly.size(),(unsigned)s_attributeSubs.size());
#endif
  // Identify integrations for watched media entities only, in small batches.
  // Registry access may be denied: normal media controls remain available.
  std::vector<String> mediaIds;
  // Requery only newly watched media players; removed IDs can be queried if
  // they are later added again.
  s_mediaRegistryQueried.erase(std::remove_if(s_mediaRegistryQueried.begin(),s_mediaRegistryQueried.end(),[&](const String& id){return !contains(wanted,id);}),s_mediaRegistryQueried.end());
  for (const String& id : wanted) if (id.startsWith("media_player.")&&!contains(s_mediaRegistryQueried,id)) mediaIds.push_back(id);
  for (size_t i=0; i<mediaIds.size(); i+=REG_BATCH) {
    JsonDocument d(psram());
    const uint32_t id=s_nextId++;
    d["id"]=id;
    d["type"]="config/entity_registry/get_entries";
    JsonArray batch=d["entity_ids"].to<JsonArray>();
    for (size_t k=i;k<std::min(i+REG_BATCH,mediaIds.size());++k) batch.add(mediaIds[k]);
    if(!d.overflowed()&&sendJson(d)){
      s_mediaRegistryIds.push_back(id);
      for(size_t k=i;k<std::min(i+REG_BATCH,mediaIds.size());++k)s_mediaRegistryQueried.push_back(mediaIds[k]);
    }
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
      // A delayed call must not block unrelated entities, but never let
      // a later command overtake an earlier command to the same target.
      auto ready=s_calls.end();
      const uint32_t now=millis();
      for(auto it=s_calls.begin();it!=s_calls.end();++it){
        if(it->deferred&&int32_t(now-it->due)<0)continue;
        bool blocked=false;
        for(auto earlier=s_calls.begin();earlier!=it;++earlier)
          if(earlier->target==it->target||!earlier->target.length()||!it->target.length()){blocked=true;break;}
        if(!blocked){ready=it;break;}
      }
      if(ready==s_calls.end())return;
      c=std::move(*ready);
      s_calls.erase(ready);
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
    if(c.native)debugSerial.printf("HA native send id=%u %s.%s entity=%s%s%s\n",
      (unsigned)id,c.domain.c_str(),c.service.c_str(),c.target.c_str(),
      c.domain=="climate"?" data=":"",c.domain=="climate"?c.data.c_str():"");
    bool climateTrace=false;
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
    climateTrace=c.domain=="climate";
    if(climateTrace){
      String wire;
      serializeJson(d,wire);
      debugSerial.printf("HA climate wire t=%lu source=%s %s\n",
        (unsigned long)millis(),c.native?"extension":"legacy",wire.c_str());
    }
#endif
    const uint32_t sentAt=millis();
    cancelEntityRefresh(c.target);
    // A newer command supersedes refresh requests from older in-flight calls.
    for(auto& older:s_pending)if(older.entity==c.target)older.refreshMs=0;
    if(sendJson(d))s_pending.push_back({id,c.target,c.tracking,c.native,climateTrace,sentAt,c.refreshMs});
    else {
      if(c.native)debugSerial.printf("HA native send failed id=%u\n",(unsigned)id);
      Lock g;finishCall(c.tracking,c.target,false);
      s_failures.push_back({c.target,"Home Assistant send failed"});
    }
  }
}

// Request at most one delayed refresh per target, after successful service
// acknowledgement. No periodic polling, retries or module callbacks.
void sendDueEntityRefreshes() {
  const uint32_t now=millis();
  for(size_t i=0;i<s_entityRefreshes.size();){
    if(int32_t(now-s_entityRefreshes[i].due)<0){++i;continue;}
    const String entity=s_entityRefreshes[i].entity;
    s_entityRefreshes.erase(s_entityRefreshes.begin()+i);
    bool busy=false;
    {
      Lock g;
      if(s_link!=HA_CONNECTED)return;
      for(const auto& c:s_calls)if(c.target==entity||!c.target.length()){busy=true;break;}
    }
    if(busy)continue;
    for(const auto& p:s_pending)if(p.entity==entity){busy=true;break;}
    if(busy)continue;
    JsonDocument d(psram());
    const uint32_t id=s_nextId++;
    d["id"]=id;d["type"]="call_service";d["domain"]="homeassistant";
    d["service"]="update_entity";d["target"]["entity_id"]=entity;
    debugSerial.printf("HA native refresh id=%u entity=%s\n",(unsigned)id,entity.c_str());
    if(sendJson(d))s_pending.push_back({id,entity,0,true,false,now,0});
    else debugSerial.printf("HA native refresh send failed id=%u\n",(unsigned)id);
  }
}

void haTask(void*) {
  for (;;) {
    uint32_t credGen;
    bool configured;
    {
      Lock g;
      credGen = s_credGen;
      configured = s_url.length() && s_token.length();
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
    if (!configured) {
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
      String url, host, err;
      {
        Lock g;
        // The URL is needed only when opening a connection. Authentication
        // reads the token separately in the auth_required handler.
        if (credGen != s_credGen) continue;
        url = s_url;
      }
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
      sendDueEntityRefreshes();
      regStep();
      refreshWeather(millis());
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
      forecastStep();
#endif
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

static void refreshWantedEntitiesLocked() {
  std::vector<String> sorted = s_dashboardWanted;
  sorted.insert(sorted.end(), s_audioWanted.begin(), s_audioWanted.end());
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
  sorted.insert(sorted.end(), s_moduleWanted.begin(), s_moduleWanted.end());
#endif
  std::sort(sorted.begin(), sorted.end());
  sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
  if (sorted == s_wanted) return;
  s_wanted = sorted;
  std::vector<Entry> next;
  for (const String& id : sorted) {
    Entry* old = findEntry(id.c_str());
    next.push_back(old ? *old : Entry{id, HaEntity(),millis(),false});
  }
  s_store.swap(next);
  s_wantedGen++;
  s_version++;
}

static void refreshWantedEntities(){Lock g;refreshWantedEntitiesLocked();}

void haSetEntities(const std::vector<String>& ids) {
  s_dashboardWanted = ids;
  refreshWantedEntities();
}
void haSetAudioEntities(const std::vector<String>& ids) {
  if (ids == s_audioWanted) return;
  s_audioWanted = ids;
  refreshWantedEntities();
}

#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
void haSetModuleEntities(const std::vector<String>& ids) {
  if (ids == s_moduleWanted) return;
  s_moduleWanted = ids;
  refreshWantedEntities();
}
#endif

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

#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
bool haSetNativeRawEntities(const std::vector<String>& ids,bool force) {
  RawId* next=ids.empty()?nullptr:static_cast<RawId*>(heap_caps_calloc(ids.size(),sizeof(RawId),MALLOC_CAP_SPIRAM));
  if(!ids.empty()&&!next) return false;
  for(size_t i=0;i<ids.size();++i) strlcpy(next[i].id,ids[i].c_str(),HA_RAW_ID);
  Lock g;
  heap_caps_free(s_nativeRaw);s_nativeRaw=next;s_nativeRawCount=ids.size();
  ++s_wantedGen;
  return true;
}
#endif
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

#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
int haWeatherForecast(const String& entity,bool daily,unsigned index,HaForecastPoint& out){
  if(!s_lock||!entity.startsWith("weather.")||entity.length()>=64||index>=FORECAST_POINTS)return -1;
  Lock g;if(s_link!=HA_CONNECTED)return -1;
  if(!s_forecasts){
    s_forecasts=(ForecastSlot*)heap_caps_calloc(FORECAST_SLOTS,sizeof(ForecastSlot),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT);
    if(!s_forecasts)return -1;
  }
  uint32_t now=millis();ForecastSlot* slot=nullptr;ForecastSlot* victim=nullptr;
  for(unsigned i=0;i<FORECAST_SLOTS;++i){
    auto& f=s_forecasts[i];
    if(entity==f.entity&&daily==f.daily){slot=&f;break;}
    if(!f.id&&!f.requested&&(!victim||!f.entity[0]||now-f.lastUse>now-victim->lastUse))victim=&f;
  }
  if(!slot){
    if(!victim)return 0;slot=victim;memset(slot,0,sizeof(*slot));
    strlcpy(slot->entity,entity.c_str(),sizeof(slot->entity));slot->daily=daily;slot->requested=true;
  }
  slot->lastUse=now;
  if(!slot->requested&&!slot->id&&
    ((slot->failed&&now-slot->attempt>=FORECAST_RETRY)||(!slot->failed&&slot->valid&&now-slot->updated>=FORECAST_TTL)||(!slot->failed&&!slot->valid&&now-slot->attempt>=FORECAST_RETRY)))slot->requested=true;
  if(!slot->valid)return slot->requested||slot->id?0:slot->failed?-1:0;
  if(index>=slot->count)return -2;
  out=slot->points[index];
  // Convert hourly timestamps to device local time, preserving daily calendar dates.
  if(!daily){time_t stamp;tm local{};if(historyEpoch(out.datetime,stamp)&&localtime_r(&stamp,&local))
    strftime(out.datetime,sizeof(out.datetime),"%Y-%m-%dT%H:%M:%S",&local);}
  return 1;
}
#endif
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
void haSetModuleSubscriptions(const std::vector<String>& ids,const std::vector<HaAttributeRequest>& requests,const std::vector<String>& projectionOnly){
  if(!s_lock)return;
  Lock g;
  // Publish the watched entities and projection policy together. Never expose
  // an old watched sensor with its projection already removed, or vice versa.
  if(s_projectionOnly!=projectionOnly){s_projectionOnly=projectionOnly;++s_wantedGen;}
  const size_t n=std::min(requests.size(),size_t(HA_ATTRIBUTE_LIMIT));
  bool same=n==s_attributeCount;
  for(size_t i=0;same&&i<n;++i)same=s_attributes[i].request==requests[i];
  if(!same){
    auto* next=n?static_cast<AttributeSlot*>(heap_caps_calloc(n,sizeof(AttributeSlot),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)):nullptr;
    if(n&&!next){
      debugSerial.println("HA: projection cache allocation failed; full sensor subscriptions remain blocked");
      // Keep no stale cache and fail closed, not a full sensor subscription.
      for(size_t j=0;j<s_attributeCount;++j)attributeClear(s_attributes[j]);
      heap_caps_free(s_attributes);s_attributes=nullptr;s_attributeCount=0;
    }else{
      for(size_t i=0;i<n;++i){
        next[i].request=requests[i];next[i].requestedAt=millis();
        for(size_t j=0;j<s_attributeCount;++j)if(s_attributes[j].request==requests[i]){
          next[i]=s_attributes[j];memset(s_attributes[j].values,0,sizeof(s_attributes[j].values));break;
        }
      }
      for(size_t j=0;j<s_attributeCount;++j)attributeClear(s_attributes[j]);
      heap_caps_free(s_attributes);s_attributes=next;s_attributeCount=n;
    }
    ++s_wantedGen;
  }
  if(ids!=s_moduleWanted){s_moduleWanted=ids;refreshWantedEntitiesLocked();}
}
void haAttributeStatus(const HaAttributeRequest& request,JsonObject out){
  if(!s_lock){out["status"]="HA not initialized";return;}
  Lock g;
  Entry* en=findEntry(request.entity);
  out["entity"]=String(request.entity);out["attribute"]=String(request.attribute);out["member"]=String(request.member);
  out["connected"]=s_link==HA_CONNECTED;
  out["entity_known"]=en&&en->e.known;
  if(en&&en->e.known)out["state"]=en->e.state;
  for(size_t i=0;i<s_attributeCount;++i){
    const auto& slot=s_attributes[i];if(!(slot.request==request))continue;
    out["registered"]=true;out["received"]=slot.valid;out["rows"]=slot.count;
    out["source"]=slot.projected?"template":"entity";
    unsigned present=0;for(unsigned j=0;j<slot.count;++j)if(slot.values[j])++present;
    out["values_present"]=present;out["page_mask"]=slot.pages;out["text_limit"]=slot.request.textLimit;return;
  }
  out["registered"]=false;out["received"]=false;
}
int haReadAttribute(const HaAttributeRequest& request,unsigned index,char* out,size_t cap,unsigned& count,unsigned offset,unsigned* total){
  count=0;if(total)*total=0;if(!out||!cap)return -1;out[0]=0;
  Lock g;
  Entry* en=findEntry(request.entity);
  // 0 means pending initial data, not a failed/missing attribute. Bound the
  // loading state so an unreachable HA server cannot leave it spinning forever.
  constexpr uint32_t INITIAL_DATA_MS=20000;
  if(s_link!=HA_CONNECTED){
    const bool connecting=s_link==HA_WAITING_WIFI||s_link==HA_CONNECTING||s_link==HA_AUTHENTICATING;
    if(connecting&&millis()<INITIAL_DATA_MS)return 0;
    return -1;
  }
  for(size_t i=0;i<s_attributeCount;++i){
    const auto& slot=s_attributes[i];if(!(slot.request==request))continue;
    const bool pending=millis()-slot.requestedAt<INITIAL_DATA_MS;
    if(!slot.received)return pending?0:-1;
    if(!en||!en->e.known||en->e.state=="unknown"||en->e.state=="unavailable"||!slot.valid)return -1;
    count=slot.count;if(index>=count)return -2;
    if(slot.projected&&!(slot.pages&(1u<<(index/attributePageSize(request)))))return pending?0:-1;
    if(!slot.values[index])return -1;
    const size_t bytes=strlen(slot.values[index]);if(total)*total=bytes;
    if(offset>bytes||(offset<bytes&&((unsigned char)slot.values[index][offset]&0xc0)==0x80))return -1;
    newsText(out,cap,slot.values[index]+offset);return 1;
  }
  return -1;
}
int haNewsEntry(const String& id,unsigned index,HaNewsPoint& out,unsigned& count){
  Lock g;count=0;out={};
  Entry* en=findEntry(id.c_str());
  if(s_link!=HA_CONNECTED||!en||!en->e.known||en->e.state=="unknown"||en->e.state=="unavailable")return -1;
  auto* slot=newsFind(id.c_str());if(!slot)return -1;
  slot->used=millis();count=slot->count;
  if(index>=count)return -2;
  out=slot->points[index];return 1;
}
#endif
bool haNativeStatePending(const String& id) {
  if(!s_lock)return false;
  Lock g;
  constexpr uint32_t WAIT_MS=20000;
  const uint32_t now=millis();
  if(s_link!=HA_CONNECTED){
    const bool connecting=s_link==HA_WAITING_WIFI||s_link==HA_CONNECTING||s_link==HA_AUTHENTICATING;
    return connecting&&now-s_linkChangedAt<WAIT_MS;
  }
  const Entry* entry=findEntry(id.c_str());
  return entry&&!entry->received&&now-entry->requestedAt<WAIT_MS;
}
bool haGetEntity(const String& id, HaEntity& out) {
  Lock g;
  Entry* en = findEntry(id.c_str());
  if (!en) return false;
  out = en->e;
  return true;
}

bool haGetFreshEntity(const String& id, HaEntity& out) {
  if(!s_lock)return false;
  Lock g;
  if(s_link!=HA_CONNECTED)return false;
  const Entry* en=findEntry(id.c_str());
  if(!en||!en->fresh||!en->e.known)return false;
  out=en->e;return true;
}

bool haEntityStateMatches(const String& id, const String& states) {
  if (!s_lock) return false;
  Lock g;
  if (s_link != HA_CONNECTED) return false;
  const Entry* en = findEntry(id.c_str());
  if (!en || !en->e.known) return false;
  const String& state = en->e.state;
  if (!state.length() || state == "unknown" || state == "unavailable") return false;
  const char* start = states.c_str();
  while (*start) {
    const char* end = strchr(start, ',');
    const size_t len = end ? size_t(end - start) : strlen(start);
    if (len == state.length() && !memcmp(start, state.c_str(), len)) return true;
    if (!end) break;
    start = end + 1;
  }
  return false;
}

bool haEntityRevision(const String& id,uint32_t& version) {
  version=0;
  if(!s_lock)return false;
  Lock g;
  if(s_link!=HA_CONNECTED)return false;
  Entry* en=findEntry(id.c_str());
  if(!en||!en->e.known)return false;
  version=en->e.version;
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

bool haCallNativeService(const String& domain,const String& service,const String& target,
                         const String& dataJson,uint16_t delayMs,const String& supersedeService,uint16_t refreshMs) {
  if(!s_lock||delayMs>1000||(delayMs&&supersedeService.length())||
     (refreshMs&&(refreshMs<5000||refreshMs>30000||!target.length())))return false;
  Lock g;
  if(s_link!=HA_CONNECTED)return false;
  if(delayMs){
    // Coalesce only within the most recent command for this entity.
    // A mode change or other action is an ordering barrier.
    for(auto it=s_calls.rbegin();it!=s_calls.rend();++it){
      if(it->target!=target){if(!it->target.length())break;continue;}
      if(it->native&&it->deferred&&it->domain==domain&&it->service==service){
        it->data=dataJson;it->due=millis()+delayMs;it->refreshMs=refreshMs;return true;
      }
      break;
    }
  }
  // The original UI discards an unsent temperature adjustment when the
  // user explicitly chooses a new mode. Only supersede the latest matching
  // deferred native call, never a command already sent or a different target.
  auto superseded=s_calls.end();
  if(supersedeService.length()){
    for(auto it=s_calls.end();it!=s_calls.begin();){
      --it;
      if(!it->target.length())break;
      if(it->target!=target)continue;
      if(it->native&&it->deferred&&it->domain==domain&&it->service==supersedeService)
        superseded=it;
      break;
    }
  }
  if(s_calls.size()>=MAX_QUEUED_CALLS&&superseded==s_calls.end())return false;
  if(superseded!=s_calls.end())s_calls.erase(superseded);
  s_calls.push_back({domain,service,target,dataJson,0,millis()+delayMs,true,delayMs!=0,refreshMs});
  return true;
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
  File f = fs.open(sdLayout().haList, "r");
  if (!f) f = fs.open(sdLayout().haListBackup, "r"); // interrupted replacement
  return f;
}

bool haRefreshSdEntityList(String& err) {
  if (!wallOnSd()) { err = "SD card not mounted"; return false; }
  auto& fs = wallFs();
  fs.remove(sdLayout().haListTemp);
  File file = fs.open(sdLayout().haListTemp, "w");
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
    File check = fs.open(sdLayout().haListTemp, "r");
    ok = check && check.size() == bytes && bytes >= sizeof(prefix) - 1 + (size_t)n;
    if (check) check.close();
  }
  if (!ok) {
    fs.remove(sdLayout().haListTemp);
    if (!err.length()) err = "Could not write the complete entity catalogue to SD";
    return false;
  }
  // Keep the last good catalogue until a fully written replacement exists.
  // If power is lost between renames, the reader can still open the backup.
  if (fs.exists(sdLayout().haList)) {
    if (fs.exists(sdLayout().haListBackup) && !fs.remove(sdLayout().haListBackup)) {
      fs.remove(sdLayout().haListTemp);
      err = "Cannot remove previous catalogue backup";
      return false;
    }
    if (!fs.rename(sdLayout().haList, sdLayout().haListBackup)) {
      fs.remove(sdLayout().haListTemp);
      err = "Cannot preserve previous entity catalogue";
      return false;
    }
  }
  if (!fs.rename(sdLayout().haListTemp, sdLayout().haList)) {
    if (fs.exists(sdLayout().haListBackup)) fs.rename(sdLayout().haListBackup, sdLayout().haList);
    fs.remove(sdLayout().haListTemp);
    err = "Cannot install refreshed entity catalogue";
    return false;
  }
  fs.remove(sdLayout().haListBackup);
  debugSerial.printf("HA: entity list updated, %u entities, %u bytes, %u ms (SD streaming)\n",
    (unsigned)count, (unsigned)bytes, (unsigned)(millis() - started));
  return true;
}
#endif

static bool readMediaJpeg(HTTPClient& http, uint8_t*& bytes, size_t& length, bool allowPng = false, size_t limit = 512 * 1024, bool musicDiagnostic = false) {
  http.setConnectTimeout(3000);
  http.setTimeout(5000);
  const int code = http.GET();
  const int declared = http.getSize();
  if(musicDiagnostic) debugSerial.printf("Music art HTTP: status=%d content_length=%d\n",code,declared);
  if (code != 200) { if(musicDiagnostic && declared>0 && declared<=256){String body=http.getString(); debugSerial.printf("Music art HTTP: error=%s\n",body.c_str());} http.end(); return false; }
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
  const bool jpeg = length >= 4 && bytes[0] == 0xFF && bytes[1] == 0xD8 && bytes[length-2] == 0xFF && bytes[length-1] == 0xD9;
  static const uint8_t pngSignature[] = {137,80,78,71,13,10,26,10};
  const bool png = allowPng && length >= 24 && !memcmp(bytes,pngSignature,sizeof(pngSignature));
  const bool ok = (declared < 0 || length == (size_t)declared) && (jpeg || png);
  if(musicDiagnostic) debugSerial.printf("Music art HTTP: received=%u jpeg=%d png=%d valid=%d\n",static_cast<unsigned>(length),jpeg,png,ok);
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
  return readMediaJpeg(http, bytes, length, true);
}

// A URL from a Music Assistant HA response, not an extension-supplied URL.
static bool musicImageUrl(const char* url) {
  if(!url||!url[0]||strnlen(url,257)>256)return false;
  for(const unsigned char* p=reinterpret_cast<const unsigned char*>(url);*p;++p)
    if(*p<=32||*p==127||*p=='#'||*p=='\\')return false;
  if(!strncmp(url,"/api/",5))return !strstr(url,"..")&&!strstr(url,"%");
  const char* host=!strncmp(url,"http://",7)?url+7:!strncmp(url,"https://",8)?url+8:nullptr;
  if(!host||!*host)return false;
  const char* path=strchr(host,'/');
  if(!path||path==host)return false;
  for(const char* c=host;c<path;++c)if(*c=='@'||*c=='?'||*c=='%')return false;
  return true;
}
bool haMusicThumbnail(const String& url, uint8_t*& bytes, size_t& length) {
  bytes=nullptr;length=0;
  if(!musicImageUrl(url.c_str()))return false;
  // Keep the image body unchunked for the capped stream reader.
  HTTPClient http;String token,err,path=url;
  // MA's own proxy supports a size parameter. Leave other URLs untouched.
  if(path.indexOf("/imageproxy/")>=0&&path.endsWith("?size=0"))
    path=path.substring(0,path.length()-1)+"80";
  if(path.startsWith("/api/")){
    if(!openHa(http,path.c_str(),token,err))return false;
  }else if(!http.begin(path)){debugSerial.println("Music art HTTP: begin failed");return false;}
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  // P4 has substantially more PSRAM; keep the S3 download budget unchanged.
#if CONFIG_IDF_TARGET_ESP32P4
  constexpr size_t maxBytes=512*1024;
  constexpr uint32_t maxDimension=1024;
#else
  constexpr size_t maxBytes=96*1024;
  constexpr uint32_t maxDimension=512;
#endif
  constexpr uint32_t caps=MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT;
  // Reserve space for the response plus other firmware activity.
  if(heap_caps_get_free_size(caps)<maxBytes+128*1024||
     heap_caps_get_largest_free_block(caps)<maxBytes)return false;
  if(!readMediaJpeg(http,bytes,length,true,maxBytes,true))return false;
  uint32_t w=0,h=0;
  static const uint8_t png[]={137,80,78,71,13,10,26,10};
  if(length>=24&&!memcmp(bytes,png,sizeof(png))){
    const auto be32=[](const uint8_t* p){return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3];};
    w=be32(bytes+16);h=be32(bytes+20);
  }else{
    // Read JPEG SOF dimensions before passing untrusted data to the decoder.
    size_t p=2;
    while(p<length&&bytes[p++]==0xff){
      while(p<length&&bytes[p]==0xff)++p;
      if(p>=length)break;
      const uint8_t marker=bytes[p++];
      if(marker==0xda||marker==0xd9||p+2>length)break;
      if(marker==0x01||(marker>=0xd0&&marker<=0xd7))continue;
      const size_t n=(size_t(bytes[p])<<8)|bytes[p+1];
      if(n<2||n>length-p)break;
      if(marker>=0xc0&&marker<=0xcf&&marker!=0xc4&&marker!=0xc8&&marker!=0xcc){
        if(n>=8){h=(uint32_t(bytes[p+3])<<8)|bytes[p+4];w=(uint32_t(bytes[p+5])<<8)|bytes[p+6];}
        break;
      }
      p+=n;
    }
  }
  // Conservative allowance for a full RGBA decode plus scratch/headroom.
  const size_t decodeBudget=(w&&h&&w<=maxDimension&&h<=maxDimension)?size_t(w)*h*4:0;
  if(!decodeBudget||heap_caps_get_free_size(caps)<decodeBudget+128*1024||
     heap_caps_get_largest_free_block(caps)<decodeBudget){
    debugSerial.printf("Music art HTTP: source dimensions/headroom refused %lu x %lu\n",static_cast<unsigned long>(w),static_cast<unsigned long>(h));
    heap_caps_free(bytes);bytes=nullptr;length=0;return false;
  }
  return true;
}
static void copyMusicImage(HaMusicRow& row,const char* url) {
  if(musicImageUrl(url))strlcpy(row.image,url,sizeof(row.image));
}
static bool musicCollectionUri(const String& uri,bool album) {
  const char* prefix=album?"library://album/":"library://artist/";
  size_t n=strlen(prefix);
  if(!uri.startsWith(prefix)||uri.length()<=n||uri.length()>128)return false;
  for(size_t i=n;i<uri.length();++i)if(uri[i]<'0'||uri[i]>'9')return false;
  return true;
}
static void copyMusicText(char* dest,size_t capacity,const char* src) {
  size_t len=std::min(strlen(src),capacity-1);
  if(src[len])while(len&&((static_cast<unsigned char>(src[len])&0xc0)==0x80))--len;
  memcpy(dest,src,len);dest[len]=0;
}
// HA only implements browse_media over WebSocket. Use a single request on
// a worker-local client, no subscriptions and no replay. The existing socket
// library rejects frames above its 15 KiB limit before allocating them.
static bool musicBrowse(const String& entity,const String& uri,bool album,HaMusicPage& page) {
  if(!musicCollectionUri(uri,album))return false;
  String url,token,host,err;
  {Lock g;if(s_credGen!=page.credentials||s_link!=HA_CONNECTED||s_linkChangedAt!=page.linkStamp)return false;url=s_url;token=s_token;}
  uint16_t port=0;
  if(!token.length()||!parseUrl(url,host,port,err))return false;
  WebSocketsClient ws;
  bool done=false,ok=false,connected=false;
  unsigned phase=0;
  auto send=[&](JsonDocument& doc){
    String body;serializeJson(doc,body);
    return !doc.overflowed()&&body.length()&&ws.sendTXT(body);
  };
  ws.begin(host.c_str(),port,"/api/websocket","");
  ws.setReconnectInterval(1000);
  ws.onEvent([&](WStype_t type,uint8_t* payload,size_t length){
    if(done)return;
    if(type==WStype_CONNECTED){if(connected)done=true;connected=true;ws.setReconnectInterval(60000);return;}
    if(type==WStype_DISCONNECTED){if(connected)done=true;return;}
    if(type==WStype_ERROR){done=true;return;}
    if(type!=WStype_TEXT)return;
    if(!length||length>15*1024||!haMusicPageCurrent(page)){done=true;return;}
    JsonDocument filter(psram()),doc(psram());
    filter["type"]=true;filter["id"]=true;filter["success"]=true;
    filter["result"]["media_content_id"]=true;
    auto rowFilter=filter["result"]["children"][size_t(0)].to<JsonObject>();
    rowFilter["title"]=true;rowFilter["media_class"]=true;rowFilter["media_content_id"]=true;
    rowFilter["can_play"]=true;rowFilter["can_expand"]=true;rowFilter["thumbnail"]=true;
    if(filter.overflowed()||deserializeJson(doc,payload,length,DeserializationOption::Filter(filter))){done=true;return;}
    const char* event=doc["type"]|"";
    if(phase==0&&!strcmp(event,"auth_required")){
      JsonDocument auth(psram());auth["type"]="auth";auth["access_token"]=token;
      phase=1;if(!send(auth))done=true;return;
    }
    if(phase==1&&!strcmp(event,"auth_ok")){
      JsonDocument req(psram());req["id"]=1;req["type"]="media_player/browse_media";
      req["entity_id"]=entity;req["media_content_type"]="music";req["media_content_id"]=uri;
      phase=2;if(!send(req))done=true;return;
    }
    if(phase!=2||strcmp(event,"result")||doc["id"].as<unsigned>()!=1||!(doc["success"]|false)){done=true;return;}
    if(uri!=String(doc["result"]["media_content_id"]|"")){done=true;return;}
    JsonArrayConst children=doc["result"]["children"].as<JsonArrayConst>();
    if(children.isNull()){done=true;return;}
    unsigned index=0;
    for(JsonObjectConst child:children){
      if(strcmp(child["media_class"]|"",album?"track":"album"))continue;
      const char* childUri=child["media_content_id"]|"";
      if(!childUri[0]||strlen(childUri)>=sizeof(page.rows[0].uri))continue;
      if(index++<page.offset)continue;
      if(page.count==HA_MUSIC_ROWS)break;
      auto& row=page.rows[page.count++];
      if((child["can_play"]|false)||(!album&&(child["can_expand"]|false)))
        strlcpy(row.uri,childUri,sizeof(row.uri));
      copyMusicText(row.name,sizeof(row.name),child["title"]|"Unnamed item");
      copyMusicImage(row,child["thumbnail"]|"");
      strlcpy(row.artist,album?"Track":"Album",sizeof(row.artist));
    }
    ok=true;done=true;
  });
  const uint32_t started=millis();
  while(!done&&millis()-started<10000&&haMusicPageCurrent(page)){
    ws.loop();vTaskDelay(pdMS_TO_TICKS(10));
  }
  done=true;ws.disconnect();
  return ok&&haMusicPageCurrent(page);
}

// Audio worker only. Restrict requests to the configured HA origin.
bool haEndpoint(String& host,uint16_t& port,String& token,String& err) {
  String url;
  { Lock g; url=s_url; token=s_token; }
  if (!token.length()) { err="Home Assistant is not configured"; return false; }
  return parseUrl(url,host,port,err);
}

bool haDownloadAudio(const String& path, uint8_t*& bytes, size_t& length, String& err) {
  bytes = nullptr; length = 0;
  if (!(path.startsWith("/api/") || path.startsWith("/local/") || path.startsWith("/media/")) ||
      path.indexOf('\r') >= 0 || path.indexOf('\n') >= 0 || path.indexOf('#') >= 0) {
    err = "Expected a Home Assistant media path"; return false;
  }
  HTTPClient http;
  String token;
  if (!openHa(http, path.c_str(), token, err)) return false;
  http.setConnectTimeout(3000);
  http.setTimeout(5000);
  const int code = http.GET();
  const int size = http.getSize();
  constexpr size_t limit = 4 * 1024 * 1024;
  if (code != 200 || size <= 0 || size_t(size) > limit) {
    err = "Media HTTP " + String(code) + " / size " + String(size); return false;
  }
  bytes = (uint8_t*)heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
  if (!bytes) { err = "Not enough memory for audio"; return false; }
  auto* stream = http.getStreamPtr();
  uint32_t last = millis(), start = last;
  while (stream && length < size_t(size) && millis()-last < 5000 && millis()-start < 30000) {
    int available = stream->available();
    if (available > 0) {
      int got = stream->read(bytes+length, min(size_t(available),size_t(size)-length));
      if (got > 0) { length += got; last = millis(); }
    } else if (!stream->connected()) break;
    else vTaskDelay(1);
  }
  if (length != size_t(size)) {
    heap_caps_free(bytes); bytes=nullptr; length=0; err="Incomplete audio response"; return false;
  }
  return true;
}

bool haMusicPage(const String& entity,const String& kind,const String& search,
                 unsigned offset,bool favorites,bool recent,HaMusicPage& page) {
  page.count=0;page.offset=offset;page.credentials=page.linkStamp=0;
  memset(page.rows,0,sizeof(page.rows));
  const bool browse=kind=="browse_album"||kind=="browse_artist";
  const bool queue=kind=="queue";
  const bool filteredSearch=kind=="search_artist"||kind=="search_album"||kind=="search_track"||kind=="search_playlist"||kind=="search_radio";
  if(!browse&&!queue&&!filteredSearch&&kind!="search"&&kind!="playlist"&&kind!="album"&&kind!="artist"&&kind!="track"&&kind!="radio")return false;
  if(offset>1000000||search.length()>128||!s_lock)return false;
  // Validate before interpolating the entity into the fixed HA template.
  if(!entity.startsWith("media_player.")||entity.length()<=13||entity.length()>71)return false;
  for(size_t i=13;i<entity.length();++i){
    const char c=entity[i];
    if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'))return false;
  }
  {
    Lock g;
    if(s_link!=HA_CONNECTED)return false;
    page.credentials=s_credGen;page.linkStamp=s_linkChangedAt;
  }
  // Keep all lookups out of the live HA registry and entity cache. Resolve
  // the integration only when a user explicitly requests a library page.
  using Body=std::unique_ptr<uint8_t,decltype(&heap_caps_free)>;
  auto post=[&](const char* path,const JsonDocument& req,size_t limit,Body& bytes,size_t& got)->bool{
    if(req.overflowed()||!haMusicPageCurrent(page))return false;
    HTTPClient http;String token,err;
    if(!openHa(http,path,token,err)||!haMusicPageCurrent(page))return false;
    http.setConnectTimeout(2500);http.setTimeout(8000);
    http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
    http.addHeader("Content-Type","application/json");
    String body;serializeJson(req,body);
    if(!body.length())return false;
    const int code=http.POST(body),length=http.getSize();
    if(code!=200||length==0||length>int(limit))return false;
    bytes.reset(static_cast<uint8_t*>(heap_caps_malloc(limit+1,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)));
    if(!bytes)return false;
    auto* stream=http.getStreamPtr();got=0;const uint32_t start=millis();
    while(stream&&got<=limit&&millis()-start<8000){
      if(length>=0&&got==size_t(length))break;
      int avail=stream->available();
      if(avail>0){
        const size_t room=limit+1-got;
        const int n=stream->read(bytes.get()+got,std::min<size_t>(avail,room));
        if(n<=0)break;
        got+=n;
      }else if(!stream->connected())break;
      else vTaskDelay(pdMS_TO_TICKS(10));
    }
    if(!got||got>limit||(length>=0&&got!=size_t(length))||(length<0&&stream&&stream->connected()))return false;
    bytes.get()[got]=0;
    return true;
  };
  String config;
  {
    JsonDocument lookup(psram());
    lookup["template"]=String("{{ config_entry_id('")+entity+"') if '"+entity+"' in integration_entities('music_assistant') else '' }}";
    Body answer(nullptr,heap_caps_free);size_t got=0;
    if(!post("/api/template",lookup,128,answer,got))return false;
    config=reinterpret_cast<const char*>(answer.get());config.trim();
    if(!config.length()||config.length()>64)return false;
    for(size_t i=0;i<config.length();++i){
      const char c=config[i];
      if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='-'))return false;
    }
    if(!haMusicPageCurrent(page))return false;
  }
  if(browse)return !favorites&&!recent&&musicBrowse(entity,search,kind=="browse_album",page);
  if(kind=="search"||kind.startsWith("search_")){
    if(!search.length())return false;
    JsonDocument req(psram());req["config_entry_id"]=config;req["name"]=search;const unsigned searchLimit=std::min(100u,offset+HA_MUSIC_ROWS);req["limit"]=searchLimit;
    if(kind.startsWith("search_"))req["media_type"].to<JsonArray>().add(kind.substring(7));
    Body bytes(nullptr,heap_caps_free);size_t got=0;
    if(!post("/api/services/music_assistant/search?return_response",req,32768,bytes,got))return false;
    JsonDocument doc(psram()),filter(psram());
    const char* groups[]={"artists","albums","tracks","playlists","radio"};
    for(const char* group:groups){auto row=filter["service_response"][group][size_t(0)].to<JsonObject>();row["uri"]=true;row["name"]=true;row["provider"]=true;row["item_id"]=true;row["image"]=true;row["artists"][size_t(0)]["name"]=true;}
    if(deserializeJson(doc,bytes.get(),got,DeserializationOption::Filter(filter)))return false;
    unsigned index=0;
    for(unsigned round=0;round<searchLimit;++round)for(const char* group:groups){
      JsonObjectConst item=doc["service_response"][group][round].as<JsonObjectConst>();
      if(item.isNull())continue;
      const char* uri=item["uri"]|"";
      if(!uri[0]||strlen(uri)>=sizeof(page.rows[0].uri))continue;
      if(index++<offset)continue;
      if(page.count>=HA_MUSIC_ROWS)return haMusicPageCurrent(page);
      auto& row=page.rows[page.count++];
      const char* mediaType=!strcmp(group,"artists")?"artist":!strcmp(group,"albums")?"album":!strcmp(group,"tracks")?"track":!strcmp(group,"playlists")?"playlist":"radio";
      if(!strcmp(item["provider"]|"","library")){
        String itemId=item["item_id"].as<String>();
        bool valid=itemId.length()>0;
        for(size_t i=0;i<itemId.length();++i)if(itemId[i]<'0'||itemId[i]>'9')valid=false;
        if(valid){
          String canonical=String("library://")+mediaType+"/"+itemId;
          if(canonical.length()<sizeof(row.uri))strlcpy(row.uri,canonical.c_str(),sizeof(row.uri));
        }
      }
      if(!row.uri[0])strlcpy(row.uri,uri,sizeof(row.uri));
      copyMusicText(row.name,sizeof(row.name),item["name"]|"Unnamed item");
      copyMusicImage(row,item["image"]|"");
      const char* artist=item["artists"][size_t(0)]["name"]|"";
      if(artist[0])snprintf(row.artist,sizeof(row.artist),"%s | %s",group,artist);else strlcpy(row.artist,group,sizeof(row.artist));
    }
    return haMusicPageCurrent(page);
  }
  JsonDocument req(psram());
  req["limit"]=HA_MUSIC_ROWS;req["offset"]=offset;
  if(queue)req["entity_id"]=entity;
  else {
    req["config_entry_id"]=config;req["media_type"]=kind;
    if(search.length())req["search"]=search;
    if(favorites)req["favorite"]=true;
    if(recent)req["order_by"]="last_played_desc";
  }
  Body bytes(nullptr,heap_caps_free);size_t got=0;
  if(!post(queue?"/api/services/music_assistant/get_queue?return_response":"/api/services/music_assistant/get_library?return_response",req,32768,bytes,got))return false;
  JsonDocument doc(psram()),filter(psram());
  JsonObject response=filter["service_response"].to<JsonObject>();
  if(queue){
    response[entity]["current_item"]["queue_item_id"]=true;
    JsonObject row=response[entity]["queue_items"][size_t(0)].to<JsonObject>();
    row["queue_item_id"]=true;
    row["name"]=true;row["media_item"]["uri"]=true;row["media_item"]["image"]=true;
    row["media_item"]["artists"][size_t(0)]["name"]=true;
  }else{
    JsonObject row=response["items"][size_t(0)].to<JsonObject>();
    row["uri"]=true;row["name"]=true;row["item_id"]=true;row["provider"]=true;row["image"]=true;row["artists"][size_t(0)]["name"]=true;
  }
  if(filter.overflowed()||deserializeJson(doc,bytes.get(),got,DeserializationOption::Filter(filter)))return false;
  JsonArrayConst rows=queue?doc["service_response"][entity]["queue_items"].as<JsonArrayConst>():doc["service_response"]["items"].as<JsonArrayConst>();
  if(rows.isNull())return false;
  auto copy=[](char* dest,size_t capacity,const char* src){
    size_t len=std::min(strlen(src),capacity-1);
    if(src[len])while(len&&((static_cast<unsigned char>(src[len])&0xc0)==0x80))--len;
    memcpy(dest,src,len);dest[len]=0;
  };
  for(JsonObjectConst row:rows){
    if(page.count==HA_MUSIC_ROWS)break;
    auto& out=page.rows[page.count++];
    const char* uri=queue?(row["media_item"]["uri"]|""):(row["uri"]|"");
    if(!queue && !strcmp(row["provider"]|"","library")){
      String itemId=row["item_id"].as<String>();
      bool valid=itemId.length()>0;
      for(size_t i=0;i<itemId.length();++i)if(itemId[i]<'0'||itemId[i]>'9')valid=false;
      if(valid){
        String canonical=String("library://")+kind+"/"+itemId;
        if(canonical.length()<sizeof(out.uri))strlcpy(out.uri,canonical.c_str(),sizeof(out.uri));
      }
    }
    if(!out.uri[0]&&strlen(uri)<sizeof(out.uri))strlcpy(out.uri,uri,sizeof(out.uri));
    const char* name=row["name"]|"";
    copy(out.name,sizeof(out.name),name[0]?name:"Unnamed item");
    copyMusicImage(out,queue?(row["media_item"]["image"]|""):(row["image"]|""));
    const char* artist=queue?(row["media_item"]["artists"][size_t(0)]["name"]|""):(row["artists"][size_t(0)]["name"]|"");
    const char* current=queue?(doc["service_response"][entity]["current_item"]["queue_item_id"]|""):"";
    const char* item=queue?(row["queue_item_id"]|""):"";
    if(current[0]&&item[0]&&!strcmp(current,item)){
      char detail[sizeof(out.artist)];
      snprintf(detail,sizeof(detail),"Now playing%s%s",artist[0]?" | ":"",artist);
      copy(out.artist,sizeof(out.artist),detail);
    }else copy(out.artist,sizeof(out.artist),artist);
  }
  return haMusicPageCurrent(page);
}

bool haMusicPageCurrent(const HaMusicPage& page) {
  if(!s_lock)return false;
  Lock g;
  return s_link==HA_CONNECTED&&s_credGen==page.credentials&&s_linkChangedAt==page.linkStamp;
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

#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
namespace {
// Date-only boundaries are local midnights; DST days can be 23/25 hours.
bool calendarMidnight(uint32_t date,time_t& stamp) {
  const int y=date/10000,m=date/100%100,d=date%100;
  if(y<1970||y>2099||m<1||m>12||d<1||d>31)return false;
  tm parts{};parts.tm_year=y-1900;parts.tm_mon=m-1;parts.tm_mday=d;parts.tm_isdst=-1;
  stamp=mktime(&parts);
  return stamp!=(time_t)-1&&parts.tm_year==y-1900&&parts.tm_mon==m-1&&parts.tm_mday==d;
}
bool calendarRange(uint32_t from,uint32_t to,time_t& start,time_t& end) {
  return from<to&&calendarMidnight(from,start)&&calendarMidnight(to,end)&&end>start&&
    end-start<=42*86400+2*3600; // 42 civil days plus DST
}
bool calendarDateText(const char* date,char (&out)[20]) {
  if(!date||strlen(date)!=10||date[4]!='-'||date[7]!='-')return false;
  for(unsigned i=0;i<10;++i)if(i!=4&&i!=7&&(date[i]<'0'||date[i]>'9'))return false;
  const uint32_t key=(date[0]-'0')*10000000u+(date[1]-'0')*1000000u+
    (date[2]-'0')*100000u+(date[3]-'0')*10000u+(date[5]-'0')*1000u+
    (date[6]-'0')*100u+(date[8]-'0')*10u+(date[9]-'0');
  time_t stamp;if(!calendarMidnight(key,stamp))return false;
  strlcpy(out,date,sizeof(out));return true;
}
bool calendarTimestamp(JsonVariantConst field,char (&out)[20],bool& allDay) {
  const char* date=field["date"].as<const char*>();
  if(date){allDay=true;return calendarDateText(date,out);}
  const char* dt=field["dateTime"].as<const char*>();
  time_t stamp;tm local{};allDay=false;
  return dt&&historyEpoch(dt,stamp)&&localtime_r(&stamp,&local)&&
    strftime(out,sizeof(out),"%Y-%m-%dT%H:%M:%S",&local)==19;
}
void calendarText(char* dst,size_t cap,const char* src) {
  // Copy bounded text without splitting a UTF-8 code point.
  size_t n=std::min(strlen(src),cap-1);
  while(n&&(static_cast<unsigned char>(src[n])&0xc0)==0x80)--n;
  memcpy(dst,src,n);dst[n]=0;
  for(size_t i=0;i<n;++i)if(static_cast<unsigned char>(dst[i])<32)dst[i]=' ';
}
}
uint32_t haCalendarGeneration(){if(!s_lock)return 0;Lock g;return s_credGen;}
bool haCalendarRangeValid(uint32_t from,uint32_t to){time_t start,end;return calendarRange(from,to,start,end);}
bool haCalendarFetch(const String& entity,uint32_t from,uint32_t to,HaCalendarData& out) {
  out.count=0;out.incomplete=false;
  if(!entity.startsWith("calendar.")||entity.length()<=9||entity.length()>=64)return false;
  for(unsigned i=9;i<entity.length();++i){
    char c=entity[i];if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'))return false;
  }
  time_t start,end;if(!calendarRange(from,to,start,end))return false;
  // Send UTC boundaries (Z avoids query-string + escaping), preserving local days.
  const String path="/api/calendars/"+entity+"?start="+historyIso(start)+"&end="+historyIso(end);
  HTTPClient http;String token,error;
  if(!openHa(http,path.c_str(),token,error))return false;
  http.setConnectTimeout(2500);http.setTimeout(5000);
  http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
  const int code=http.GET(),declared=http.getSize();
  constexpr size_t limit=64*1024;
  // HTTP/1.0, known length only: never feed a partial or unbounded response to JSON.
  if(code!=200||declared<=0||declared>(int)limit){http.end();return false;}
  std::unique_ptr<uint8_t,decltype(&heap_caps_free)> body(
    static_cast<uint8_t*>(heap_caps_malloc(declared,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT)),heap_caps_free);
  if(!body){http.end();return false;}
  auto* stream=http.getStreamPtr();size_t got=0;
  const uint32_t began=millis();uint32_t last=began;
  while(stream&&got<(size_t)declared&&millis()-began<12000&&millis()-last<5000){
    int available=stream->available();
    if(available>0){
      int n=stream->read(body.get()+got,std::min((size_t)available,(size_t)declared-got));
      if(n>0){got+=n;last=millis();}
    } else if(!stream->connected())break;
    else vTaskDelay(1);
  }
  http.end();if(got!=(size_t)declared)return false;
  JsonDocument filter(psram()),doc(psram());
  filter[0]["start"]["date"]=true;filter[0]["start"]["dateTime"]=true;
  filter[0]["end"]["date"]=true;filter[0]["end"]["dateTime"]=true;
  filter[0]["summary"]=true;filter[0]["location"]=true;
  if(filter.overflowed()||deserializeJson(doc,static_cast<const uint8_t*>(body.get()),got,
       DeserializationOption::Filter(filter),DeserializationOption::NestingLimit(8))||
       doc.overflowed()||!doc.is<JsonArray>())return false;
  for(JsonObjectConst row:doc.as<JsonArrayConst>()){
    HaCalendarEvent event{};bool allDay=false,endAllDay=false;
    if(!calendarTimestamp(row["start"],event.start,allDay)||
       !calendarTimestamp(row["end"],event.end,endAllDay)||allDay!=endAllDay){
      out.incomplete=true;continue;
    }
    // Timed events during an autumn DST fold can have decreasing local clock
    // values. Preserve the actual date/time instead of discarding them.
    calendarText(event.summary,sizeof(event.summary),row["summary"]|"Untitled event");
    calendarText(event.location,sizeof(event.location),row["location"]|"");
    // Keep earliest 48 events even if the integration returns unsorted data.
    unsigned pos=0;while(pos<out.count&&strcmp(out.rows[pos].start,event.start)<=0)++pos;
    if(out.count==HA_CALENDAR_ROWS){out.incomplete=true;if(pos==out.count)continue;}
    else ++out.count;
    for(unsigned i=out.count-1;i>pos;--i)out.rows[i]=out.rows[i-1];
    out.rows[pos]=event;
  }
  return true;
}
#endif

}  // namespace deck
