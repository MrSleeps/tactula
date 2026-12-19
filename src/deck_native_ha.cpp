#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
#include "deck_native_ha.h"
#include "deck_native_capacity.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <deque>
#include <new>
#include <cstring>
namespace deck {
namespace {
constexpr size_t MAX_RAW=128,MAX_EVENTS=96,MAX_BYTES=96*1024,MAX_EVENT=8192,MAX_REG=256;
struct RawEvent { String id,json; bool full; };
}
struct NativeHaContext {
  std::vector<String> ids;
  std::deque<RawEvent> events;
  size_t bytes=0;
  bool overflow=false;
  HaRawHook hook=nullptr;
  uint32_t token=0,tag=0;
  HaRegDone done=nullptr;
  bool ready=false,ok=false;
  HaRegEntry* entries=nullptr;
  size_t count=0;
  char error[128]{};
};
namespace {
NativeHaContext* contexts[NATIVE_MODULE_CAPACITY]{};
NativeHaContext* current=nullptr;
SemaphoreHandle_t mutex=nullptr;
uint32_t nextToken=0;
struct Lock { Lock(){xSemaphoreTake(mutex,portMAX_DELAY);} ~Lock(){xSemaphoreGive(mutex);} };
void syncIds(bool force=false) {
  std::vector<String> ids;
  { Lock lock;for(auto* c:contexts) if(c) for(const auto& id:c->ids) ids.push_back(id); }
  std::sort(ids.begin(),ids.end());ids.erase(std::unique(ids.begin(),ids.end()),ids.end());
  if(!haSetNativeRawEntities(ids,force)) {
    Lock lock;for(auto* c:contexts) if(c) c->overflow=true;
  }
}
void registryDone(uint32_t token,bool ok,const HaRegEntry* list,size_t count,const char* error) {
  Lock lock;
  for(auto* c:contexts) if(c && c->token==token && c->done) {
    c->ok=ok && count<=MAX_REG;
    if(c->ok && count) {
      c->entries=static_cast<HaRegEntry*>(heap_caps_malloc(count*sizeof(HaRegEntry),MALLOC_CAP_SPIRAM));
      if(c->entries) {memcpy(c->entries,list,count*sizeof(HaRegEntry));c->count=count;}
      else c->ok=false;
    }
    strlcpy(c->error,c->ok?"":(error&&*error?error:"Registry result too large or out of memory"),sizeof(c->error));
    c->ready=true;break;
  }
}
}
NativeHaContext* nativeHaCreate() {
  if(!mutex) mutex=xSemaphoreCreateMutex();
  if(!mutex) return nullptr;
  auto* c=new(std::nothrow) NativeHaContext;
  if(!c)return nullptr;
  Lock lock;
  for(auto*& slot:contexts) if(!slot){slot=c;return c;}
  delete c;return nullptr;
}
void nativeHaDestroy(NativeHaContext* c) {
  if(!c)return;
  bool changed=false;
  { Lock lock;for(auto*& slot:contexts)if(slot==c){changed=!c->ids.empty();slot=nullptr;break;} }
  // Only the host registry callback remains queued; token lookup now discards it.
  heap_caps_free(c->entries);delete c;
  if(changed)syncIds();
}
void nativeHaSelect(NativeHaContext* c){current=c;}
bool nativeHaLookup(const String& tmpl,uint32_t tag,HaRegDone done) {
  auto* c=current;if(!c||!done||tmpl.length()>4096)return false;
  uint32_t token;
  {Lock lock;if(c->done)return false;token=++nextToken;if(!token)token=++nextToken;
   c->token=token;c->tag=tag;c->done=done;}
  if(haRegistryLookup(tmpl,token,registryDone))return true;
  {Lock lock;c->done=nullptr;c->token=0;}return false;
}
void nativeHaSubscribe(const char* const* ids,size_t count,HaRawHook hook) {
  auto* c=current;if(!c)return;
  std::vector<String> next;
  if(count<=MAX_RAW) for(size_t i=0;i<count;++i) if(ids[i]&&strlen(ids[i])<HA_RAW_ID)next.emplace_back(ids[i]);
  std::sort(next.begin(),next.end());next.erase(std::unique(next.begin(),next.end()),next.end());
  {Lock lock;if(c->ids==next&&c->hook==hook)return;
   c->ids.swap(next);c->hook=hook;c->events.clear();c->bytes=0;c->overflow=false;}
  syncIds();
}
void nativeHaRawEvent(const char* id,JsonObjectConst ev,bool full) {
  if(!mutex)return;
  Lock lock;
  for(auto* c:contexts) {
    if(!c||!c->hook||!std::binary_search(c->ids.begin(),c->ids.end(),String(id)))continue;
    size_t n=measureJson(ev);
    if(c->overflow||n>MAX_EVENT||c->events.size()>=MAX_EVENTS||c->bytes+n>MAX_BYTES){c->overflow=true;continue;}
    RawEvent e;e.id=id;e.full=full;
    if(serializeJson(ev,e.json)!=n||e.json.length()!=n){c->overflow=true;continue;}
    c->events.push_back(std::move(e));c->bytes+=n;
  }
}
void nativeHaPump(NativeHaContext* c) {
  if(!c)return;
  HaRegDone done=nullptr;HaRegEntry* entries=nullptr;size_t count=0;uint32_t tag=0;bool ok=false;char error[128]{};
  bool overflow=false;
  {Lock lock;
   if(c->ready){done=c->done;tag=c->tag;ok=c->ok;entries=c->entries;count=c->count;strlcpy(error,c->error,sizeof(error));
    c->done=nullptr;c->ready=false;c->entries=nullptr;c->count=0;c->token=0;}
   if(c->overflow){overflow=true;c->events.clear();c->bytes=0;c->overflow=false;}
  }
  if(done)done(tag,ok,entries,count,error);
  heap_caps_free(entries);
  if(overflow){syncIds(true);return;}
  for(unsigned i=0;i<12;++i){
    RawEvent e;HaRawHook hook;
    {Lock lock;if(c->events.empty()||c->overflow)break;e=std::move(c->events.front());c->events.pop_front();c->bytes-=e.json.length();hook=c->hook;}
    if(!hook)continue;
    JsonDocument doc;
    if(deserializeJson(doc,e.json)){Lock lock;c->overflow=true;break;}
    hook(e.id.c_str(),doc.as<JsonObjectConst>(),e.full);
  }
}
}
#endif
