#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
#include <vector>
#include <utility>
#include <lvgl.h>
#include "deck_modules.h"
#include "deck_native_capacity.h"
namespace deck {
// Native runtime: bound upload and loader with the same policy.
constexpr size_t NATIVE_MAX_ELF_BYTES = 512u * 1024u;
constexpr size_t NATIVE_MIN_PSRAM_RESERVE = 256u * 1024u;
// Match the arc's extended LVGL hit target in the touch gesture router.
constexpr int NATIVE_DRAG_HIT_PAD = 16;
bool nativeVoiceModelValidate(const uint8_t* data,size_t size);
bool nativeStart(String& error,const String& prefix=String(),const String& id=String());
bool nativeStop(const String& id,String& error);
// Owner task, before a new install is staged; updates may reuse their slot.
bool nativeCanInstall(const String& id,String& error);
bool nativeInstall(const String& id,String& error,String* message=nullptr);
bool nativeRemove(const String& id,String& error);
bool nativeConfigure(const String& id,bool autostart,const String& config,String& error);
bool nativeFieldSave(const String& id,const String& scope,const String& payload,String& error);
bool nativeWebAsset(const String&,const String&,String&);
bool nativeWebPage(const String&,const String&,String&,String&);
bool nativeWebAction(const String&,const String&,const String&,String&);
bool nativeResumeAutostart(String& error);
// Owner-task status only; no inventory scan or allocation.
bool nativeAutostartRecovery();
// Loop owner only; opt-in extensions drain at most four bounded commands.
bool nativeQueueMqttCommand(const String& id,const String& action,const String& text,uint32_t number);
void nativeTick();
struct VoiceOrbSnapshot {
  uint8_t phase=0;
  bool captions=false;
  uint32_t colour=0, accent=0;
  char heard[129]{},reply[129]{};
};
// Owner-loop only. False means Assist Display stopped or overlay disabled.
bool nativeVoiceOrbSnapshot(VoiceOrbSnapshot& out);
// Owner-loop copies only, no module memory crosses into the worker.
bool nativeSetTimerMirrors(const String& body);
void nativeMqttStates(std::vector<std::pair<String,String>>& out);
enum class NativeWidgetState : uint8_t { Starting, Missing, Stopped, Failed, Recovery, WidgetUnavailable };
NativeWidgetState nativeWidgetState(const String& key);
bool nativeStarting(const String& key);
String nativeStatus();
// Disk-only snapshot builder; safe for the extension inventory worker.
bool nativeReadInstalledInventory(JsonArray out);
// Owner-task helpers: never call from an inventory worker.
uint32_t nativeStorageRevision();
bool nativeIsRunning(const String& id);
void nativeCacheInstalledInventory(JsonArrayConst inventory,uint32_t revision);
bool nativeAttributeDiagnostics(const String& id,String& out);
bool nativeView(const String& key,ModuleWidgetView& view,const String& selection=String(),bool selected=false);
lv_obj_t* nativeDragControl(lv_obj_t* tile);
bool nativeActionPending(lv_obj_t* tile);
bool nativeDispatchAction(lv_obj_t* tile,bool allowed,String* detailWidget=nullptr);
bool nativeFrame(lv_obj_t* tile);
String nativeMediaPlayerSelection(const String& selection);
bool nativeDetailAvailable(const String& entity);
// A tile opts into tap-to-open when its registered widget supplies detail.
bool nativeWidgetHasDetail(const String& key);
bool nativeRenderDetail(const String& entity,lv_obj_t* tile,int width,int height,bool mediaSwitch=false);
// Explicit detail: the target is a persistent widget of the source tile's module.
bool nativeRenderWidgetDetail(lv_obj_t* source,const String& widget,lv_obj_t* tile,int width,int height);
bool nativeDetailAlive(lv_obj_t* tile,lv_obj_t* source=nullptr);
// Global status is owner-loop only. Render is limited to a registered widget.
bool nativeGlobalStatus(String& module,char (&text)[25],String* icon=nullptr);
bool nativeRenderGlobalDetail(const String& module,lv_obj_t* tile,int width,int height);
bool nativeRender(const String& key,const String& selection,bool selected,lv_obj_t* tile,int width,int height,const String& options=String());
bool nativeSelectionOptions(const String& module,String& json,String& error);
void nativeWidgets(JsonArray widgets);
void nativeEntities(std::vector<String>& out);
uint32_t nativeEntityRevision();
uint32_t nativeRevision();
uint32_t nativeMenuRevision();
}
