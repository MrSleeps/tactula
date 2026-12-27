// Guition deck: Home Assistant client.
//
// One FreeRTOS task owns the WebSocket (ws://<ha>/api/websocket): auth with
// a long-lived token, subscribe_entities for the entities the deck tiles use
// (in small batches, because the WebSocket library drops frames over 15 KB),
// call_service, heartbeat and reconnect. Entity state lands in a small store
// the UI reads by polling haStoreVersion(). The entity picker in the portal
// uses haFetchEntityList(): a list Home Assistant renders itself through
// /api/template (id, name, state, icon, unit), kept on flash and refreshed
// only when the user asks.
//
// The token lives only in NVS (namespace "deckha"), like the WiFi password:
// never in deck.json, backups, logs or /api responses.
#ifndef DECK_HA_H
#define DECK_HA_H

#include <Arduino.h>
#if defined(BOARD_IS_JC8012P4A1C)
#include <FS.h>
#endif
#include <ArduinoJson.h>
#include <vector>

namespace deck {

enum HaLink : uint8_t {
  HA_NOT_CONFIGURED = 0,
  HA_WAITING_WIFI,
  HA_CONNECTING,
  HA_AUTHENTICATING,
  HA_CONNECTED,
  HA_AUTH_FAILED,   // token rejected: no retries until the settings change
  HA_UNREACHABLE,
};
const char* haLinkName(HaLink s);

struct HaEntity {
  bool known = false;       // HA reported it (false = missing or removed)
  String state;
  String name;              // friendly_name
  String icon;              // "mdi:..." when the entity sets one
  String unit;              // unit_of_measurement (sensors)
  String deviceClass;       // device_class (picks a default icon)
  int brightness = -1;      // 0..255 for lights that report it
  int32_t rgb = -1;         // 0xRRGGBB from rgb_color, lights that report it
  bool lightSupportsColor = false; // supported_color_modes includes chromatic colours
  bool lightSupportsWarmth = false; // supports the color_temp mode
  int colorTempKelvin = -1; // colour-temperature lights without rgb_color
  int minColorTempKelvin = -1;
  int maxColorTempKelvin = -1;
  int level = -1;           // 0..100: cover position, fan percentage, media volume
  String mediaTitle, mediaArtist; // media_player metadata, empty when unavailable
  String mediaPicture;
  int8_t mediaMute = -1, mediaShuffle = -1;
  String mediaRepeat;
  String mediaAlbum, mediaSources; // bounded newline-separated source list
  uint32_t mediaPositionAt = 0;
  int8_t mediaWebOsPlatform = -1; // unknown, non-webOS, webOS (registry)
  String mediaApp, mediaSource;   // active app and input when reported
  int32_t mediaFeatures = -1;     // HA MediaPlayerEntityFeature mask, -1 when unreported
  float mediaPosition = NAN, mediaDuration = NAN;
  float numMin = NAN;       // input_number range and step
  float numMax = NAN;
  float numStep = NAN;
  // Climate: setpoint(s), room temperature, limits and what it is doing now.
  float target = NAN;       // temperature (single setpoint)
  float targetLow = NAN;    // target_temp_low / _high (heat_cool range)
  float targetHigh = NAN;
  float current = NAN;      // current_temperature
  float tempMin = NAN;      // min_temp / max_temp / target_temp_step
  float tempMax = NAN;
  float tempStep = NAN;
  String hvacAction;        // "heating", "cooling", "idle"...
  String hvacModes;         // hvac_modes joined with ',' ("off,heat,cool")
  // Weather domain: current observations, not forecast API data.
  float weatherTemp = NAN, weatherFeels = NAN, weatherHumidity = NAN;
  float weatherWind = NAN, weatherGust = NAN, weatherPressure = NAN;
  float weatherVisibility = NAN, weatherUV = NAN, weatherDew = NAN;
  float weatherRainChance = NAN, weatherBearing = NAN;
  String weatherTempUnit, weatherWindUnit, weatherPressureUnit, weatherVisibilityUnit;
  uint32_t version = 0;     // bumps on every change of this entity
};

void haBegin();
// Replace the URL and/or token. An empty token keeps the stored one.
void haSetCredentials(const String& url, const String& token);
void haClearCredentials();
String haUrl();
bool haHasToken();
HaLink haLink();
String haLastError();
String haServerVersion();

// Entities the deck shows; (re)subscribed whenever the set changes.
void haSetEntities(const std::vector<String>& ids);
// Loop-owned additional subscription for active notification audio outputs.
void haSetAudioEntities(const std::vector<String>& ids);
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
// Independent loop-owned module subscriptions.
void haSetModuleEntities(const std::vector<String>& ids);
#endif

// Entities another module follows itself: their subscribe_entities events
// skip the store and go to the hook on the HA task. full = {"s","a"} of a
// first state, else the diff {"+":{"s","a"},"-":{"a":[...]}}; removed
// entities arrive as full with an empty object.
using HaRawHook = void (*)(const char* id, JsonObjectConst ev, bool full);
constexpr size_t HA_RAW_ID = 72;  // longest entity id, with the terminator
// Kept in PSRAM: dozens of short Strings would sit in internal RAM.
void haSetRawEntities(const char* const* ids, size_t count, HaRawHook hook);
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
bool haSetNativeRawEntities(const std::vector<String>& ids,bool force=false);
void nativeHaRawEvent(const char* id,JsonObjectConst ev,bool full);
#endif

// One entity found by haRegistryLookup.
struct HaRegEntry {
  char entity[HA_RAW_ID];
  char extra[64];  // second template field
  char uid[96];    // registry unique_id, "" when HA has none
};
// Done on the HA task; list is valid only during the call.
using HaRegDone = void (*)(uint32_t tag, bool ok, const HaRegEntry* list, size_t count,
                           const char* err);
// Renders tmpl through /api/template (one "entity_id|extra" per line), then
// reads each entity's unique_id from the entity registry. False when a
// lookup is already queued.
bool haRegistryLookup(const String& tmpl, uint32_t tag, HaRegDone done);

// Renders a template through /api/template. Blocking, loop task only.
bool haMediaArtwork(const String& url, uint8_t*& bytes, size_t& length);
// Library thumbnails have a smaller compressed-response budget.
bool haMusicThumbnail(const String& url, uint8_t*& bytes, size_t& length);
bool haCameraSnapshot(const String& entity, uint8_t*& bytes, size_t& length);
bool haRenderTemplate(const String& tmpl, String& out, String& err);
// Copy of one entity. False when the id is not in the subscribed set.
bool haGetEntity(const String& id, HaEntity& out);
// Only a full state from the current authenticated connection is accepted.
bool haGetFreshEntity(const String& id, HaEntity& out);
constexpr unsigned HA_MUSIC_ROWS=12;
struct HaMusicRow { char uri[129], name[129], artist[49], image[257]; };
struct HaMusicPage { unsigned count=0,offset=0; uint32_t credentials=0,linkStamp=0; HaMusicRow rows[HA_MUSIC_ROWS]{}; };
// Worker-only bounded HA REST or single-item browse request; never shares the live WebSocket.
bool haMusicPage(const String& entity,const String& kind,const String& search,
                 unsigned offset,bool favorites,bool recent,HaMusicPage& page);
// Reject a completed page after credentials or the HA connection have changed.
bool haMusicPageCurrent(const HaMusicPage& page);
// A bounded wait for the initial HA state, not an unavailable entity.
bool haNativeStatePending(const String& id);
// Exact comma-separated state matches, without copying entity attributes.
// Missing, disconnected, unknown and unavailable entities never match.
bool haEntityStateMatches(const String& id, const String& states);
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
constexpr unsigned HA_ATTRIBUTE_LIMIT=32;
struct HaAttributeRequest {
  char entity[64], attribute[32], member[32];
  bool array;
  uint16_t textLimit=128; // bytes in the cached UTF-8 value
  bool operator==(const HaAttributeRequest& other) const {
    return textLimit==other.textLimit&&array==other.array&&!strcmp(entity,other.entity)&&!strcmp(attribute,other.attribute)&&!strcmp(member,other.member);
  }
};
void haSetModuleSubscriptions(const std::vector<String>& ids,const std::vector<HaAttributeRequest>& requests,const std::vector<String>& projectionOnly);
void haAttributeStatus(const HaAttributeRequest&,JsonObject);
int haReadAttribute(const HaAttributeRequest&,unsigned index,char* out,size_t cap,unsigned& count,unsigned offset=0,unsigned* total=nullptr);
struct HaNewsPoint { char title[129], summary[129], published[49]; };
// Cached feed entries, scoped to a subscribed sensor. 1=entry, -1=unavailable, -2=end.
int haNewsEntry(const String& entity,unsigned index,HaNewsPoint& out,unsigned& count);
// Calendar REST queries run on a host-owned background worker.
constexpr unsigned HA_CALENDAR_ROWS=48;
struct HaCalendarEvent {
  char start[20], end[20], summary[129], location[129];
};
struct HaCalendarData {
  unsigned count;
  bool incomplete;
  HaCalendarEvent rows[HA_CALENDAR_ROWS];
};
uint32_t haCalendarGeneration();
bool haCalendarRangeValid(uint32_t from,uint32_t to);
bool haCalendarFetch(const String& entity,uint32_t from,uint32_t to,HaCalendarData& out);
struct HaForecastPoint {
  char datetime[40], condition[32], temperature[20], low[20], rain[12];
};
// 1=point, 0=loading, -1=unavailable, -2=end of forecast.
int haWeatherForecast(const String& entity,bool daily,unsigned index,HaForecastPoint& out);
#endif
// Cheap per-entity revision for UI scheduling; no state/string copies.
// Returns false when the link is down or the entity has not been received.
bool haEntityRevision(const String& id,uint32_t& version);
// Bumps on any entity change or link change.
uint32_t haStoreVersion();

constexpr int HA_HISTORY_POINTS = 48;
struct HaHistoryKey {
  String entity;
  uint8_t hours = 24;
};
// Shared series, copied under the HA lock. NaN means no data.
void haSetHistory(const std::vector<HaHistoryKey>& keys);
void haDetailHistory(const String& entity, uint8_t hours = 24);
bool haCopyHistory(const String& entity, uint8_t hours, uint32_t& version, float* points,
                   float& low, float& high);
uint32_t haHistoryVersion();
bool haNumericState(const String& state, float& value);

// Queue a service call. target = entity_id (may be empty), dataJson = the
// service_data object as JSON text (may be empty). False when not connected.
bool haCallService(const String& domain, const String& service, const String& target,
                   const String& dataJson);
// Native calls can opt into bounded trailing-edge coalescing. Accepted
// calls remain queued after their originating surface closes.
bool haCallNativeService(const String& domain,const String& service,const String& target,
                         const String& dataJson,uint16_t delayMs,
                         const String& supersedeService=String(),uint16_t refreshMs=0);
// Tracked calls reserve a result slot until the UI takes the result. Zero = refused.
struct HaCallResult {
  bool ok = false;
  uint32_t finishedMs = 0;
  uint32_t entityVersion = 0;  // captured at the result, before later state events
};
uint32_t haCallServiceTracked(const String& domain, const String& service, const String& target,
                              const String& dataJson);
bool haTakeCallResult(uint32_t id, HaCallResult& result);
// Release a tracked result slot when the caller no longer needs it; does not cancel playback.
void haForgetCallResult(uint32_t id);
// A failed call's entity and message, one at a time, for the UI to revert and
// show. False when none is pending.
bool haTakeFailure(String& entity, String& message);

// Portal entity picker: {"updated": epoch, "count": n, "entities":
// [{"id","name","state","icon","unit"}]}. Served from a copy on flash
// (/ha_entities.json); refresh = fetch it from Home Assistant first (a
// blocking call of about a second, loop task only).
bool haFetchEntityList(String& outJson, bool refresh, String& err);
// Where that copy lives, for streaming it straight from flash.
const char* haEntityListPath();
#if defined(BOARD_IS_JC8012P4A1C)
// Loop task only: bounded per-record SD catalogue refresh and cached file.
bool haRefreshSdEntityList(String& err);
File haOpenSdEntityList();
#endif

// Bounded HA-origin audio download; caller frees with heap_caps_free.
bool haEndpoint(String& host,uint16_t& port,String& token,String& err);
bool haDownloadAudio(const String& path, uint8_t*& bytes, size_t& length, String& err);

}  // namespace deck

#endif  // DECK_HA_H
