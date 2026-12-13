// Native extension widget bridge. Legacy JSON packages are no longer executed.
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
#include "deck_modules.h"
#include "deck_native.h"
#include "deck_ha.h"
#include <ArduinoJson.h>
#include <vector>
namespace deck {
namespace {
uint32_t lastEntityRevision=0;
void subscribe(){
  std::vector<String> ids;
  nativeEntities(ids); // commits entity and projection policy atomically
}
}
void modulesBegin(){lastEntityRevision=nativeEntityRevision();subscribe();}
void modulesTick(){
  nativeTick();
  uint32_t current=nativeEntityRevision();
  if(current!=lastEntityRevision){lastEntityRevision=current;subscribe();}
}
uint32_t modulesWidgetRevision(){return nativeRevision();}
bool modulesWidgetView(const String& key,ModuleWidgetView& out,const String& selection,bool selected){
  out=ModuleWidgetView{};
  if(nativeView(key,out,selection,selected))return true;
  switch(nativeWidgetState(key)){
    case NativeWidgetState::Starting: out.title="Starting extension";out.shortTitle="Starting";out.value="Loading…";break;
    case NativeWidgetState::Stopped: out.title="Extension stopped";out.shortTitle="Stopped";out.value="Start extension";break;
    case NativeWidgetState::Failed: out.title="Extension failed";out.shortTitle="Failed";out.value="Check Extensions";break;
    case NativeWidgetState::Recovery: out.title="Extension recovery";out.shortTitle="Recovery";out.value="Check Extensions";break;
    case NativeWidgetState::WidgetUnavailable: out.title="Widget unavailable";out.shortTitle="Unavailable";out.value="Check widget";break;
    default: out.title="Extension unavailable";out.shortTitle="Missing extension";out.value="Install compatible extension";return false;
  }
  return true;
}
String modulesWidgetRegistry(){
  JsonDocument doc;doc["api"]=1;
  nativeWidgets(doc["widgets"].to<JsonArray>());
  String out;serializeJson(doc,out);return out;
}
}
#endif
