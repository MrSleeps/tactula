#pragma once
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define TACTULA_NATIVE_ABI 1u
enum { TACTULA_NATIVE_START=1, TACTULA_NATIVE_TICK=2, TACTULA_NATIVE_STOP=3, TACTULA_NATIVE_RENDER=4, TACTULA_NATIVE_ACTION=5, TACTULA_NATIVE_WEB_STATUS=6, TACTULA_NATIVE_WEB_ACTION=7, TACTULA_NATIVE_AUDIO=8, TACTULA_NATIVE_MODEL_VALIDATE=9 };
// ABI 1 append-only extension. Exchange is host-owned and valid only during
// app_main. No module literal/data pointers cross this interface.
enum { TACTULA_X_REGISTER=1, TACTULA_X_SUBSCRIBE=2, TACTULA_X_READ=3, TACTULA_X_PUBLISH=4, TACTULA_X_SETTING=5, TACTULA_X_SELECTION=6, TACTULA_X_PUBLISH_SELECTED=7, TACTULA_X_RENDER_REGISTER=10, TACTULA_X_RENDER_DONE=11, TACTULA_X_RENDER_PERSISTENT=12, TACTULA_X_RENDER_INTERVAL=13, TACTULA_X_HA_SERVICE=14, TACTULA_X_MENU=15, TACTULA_X_FIELD=16, TACTULA_X_FIELD_READ=17, TACTULA_X_CARD=18, TACTULA_X_LIVE=19, TACTULA_X_WEB_ACTION=20, TACTULA_X_CONNECTION=21, TACTULA_X_WIDGET_OPTION=22, TACTULA_X_WIDGET_OPTION_READ=23, TACTULA_X_NOTIFICATION=24, TACTULA_X_TOGGLE_RENDER=25, TACTULA_X_DEVICE_INFO=26, TACTULA_X_TIME=27, TACTULA_X_DRAW_BEGIN=28, TACTULA_X_DRAW_ADD=29, TACTULA_X_DRAW_END=30, TACTULA_X_SETTING_ENTITY=31, TACTULA_X_HA_STATE=32, TACTULA_X_BIND_ARC=33, TACTULA_X_ARC_DRAG=34, TACTULA_X_DETAIL_REGISTER=35, TACTULA_X_DETAIL_CONTEXT=36, TACTULA_X_HA_SERVICE_DEFERRED=37, TACTULA_X_HA_SERVICE_SUPERSEDE=38, TACTULA_X_HA_SERVICE_REFRESH=39, TACTULA_X_HA_MEDIA_ATTRIBUTE=40, TACTULA_X_HA_MEDIA_ARTWORK=41, TACTULA_X_HA_WEATHER_ATTRIBUTE=42, TACTULA_X_HA_WEATHER_FORECAST=43, TACTULA_X_WEATHER_ARTWORK=44, TACTULA_X_MEDIA_OUTPUT_AT=45, TACTULA_X_MEDIA_OUTPUT_SELECT=46, TACTULA_X_HA_NEWS_ENTRY=47, TACTULA_X_ENTITY_POLICY=48, TACTULA_X_HA_ATTRIBUTE_REGISTER=49, TACTULA_X_HA_ATTRIBUTE_READ=50, TACTULA_X_HA_ATTRIBUTE_READ_CHUNK=51, TACTULA_X_HA_MUSIC_REQUEST=52, TACTULA_X_HA_MUSIC_ROW=53, TACTULA_X_HA_MUSIC_PLAYER=54, TACTULA_X_DETAIL_OPEN=55, TACTULA_X_HA_MUSIC_BROWSE=56, TACTULA_X_HA_MUSIC_THUMBNAIL=57, TACTULA_X_WIDGET_ENTITY_LIST=58, TACTULA_X_WIDGET_ENTITY_AT=59, TACTULA_X_NOTIFICATION_SOUND=60, TACTULA_X_MQTT_COMMAND=61, TACTULA_X_NOTIFICATION_OUTPUT=62, TACTULA_X_GLOBAL_STATUS=63, TACTULA_X_VOICE_ORB=65, TACTULA_X_MQTT_STATE=66, TACTULA_X_NOTIFICATION_REPEAT=67 };
enum { TACTULA_RENDER_REPAINT=0, TACTULA_RENDER_CREATE=1, TACTULA_RENDER_UPDATE=2, TACTULA_RENDER_RESIZE=3, TACTULA_RENDER_FRAME=4 };
typedef struct {
  char config[64];                 // user-supplied entity prefix (read-only)
  char module[32], widget[32];
  char title[49], icon[65], entity[72];
  char value[129], secondary_title[49], secondary[129], unit[24];
  int32_t progress;                // -1 unknown; 0..100 known
  uint32_t width,height,has_progress;
  // Optional selection extension, probed by TACTULA_X_SETTING before use.
  char selection[64];
  uint32_t selection_index;
} tactula_native_exchange;
// Theme snapshot uses semantic colours, not private firmware globals.
typedef struct {
  uint32_t size,flags;
  uint32_t background,tile,border,chip,text,text_on,title,muted,ok,track,panel,button;
} tactula_native_theme;
enum { TACTULA_THEME_MODERN=1, TACTULA_THEME_GLASS=2, TACTULA_THEME_DAY=4 };
// DEVICE_INFO: set exchange.entity to a selector; returns 0 on success.
// Available in every lifecycle event; read-only, no allocations required.
// display: width/height = current logical screen pixels.
// internal_ram / psram: width = free bytes, height = largest free block,
// has_progress = total bytes, selection_index = minimum free bytes since boot.
// capabilities: width = bitmask below. Support does not imply connectivity.
// Unknown selectors/older hosts return -1. All other exchange fields unchanged.
enum {
 TACTULA_CAP_HA=1u<<0, TACTULA_CAP_CAMERA=1u<<1,
 TACTULA_CAP_HTTP=1u<<2, TACTULA_CAP_MQTT=1u<<3,
 TACTULA_CAP_TLS=1u<<4, TACTULA_CAP_JPEG=1u<<5,
 TACTULA_CAP_WEB_PAGE=1u<<6, TACTULA_CAP_NOTIFICATION=1u<<7,
 TACTULA_CAP_TOGGLE=1u<<8, TACTULA_CAP_PSRAM=1u<<9,
 TACTULA_CAP_THEME=1u<<10, TACTULA_CAP_WIDGET_OPTIONS=1u<<11, TACTULA_CAP_TIME=1u<<12, TACTULA_CAP_VECTOR=1u<<13, TACTULA_CAP_CALENDAR=1u<<20, TACTULA_CAP_WIDGET_ENTITY_LIST=1u<<21, TACTULA_CAP_NOTIFICATION_SOUND=1u<<22, TACTULA_CAP_MQTT_COMMAND=1u<<23, TACTULA_CAP_NOTIFICATION_OUTPUT=1u<<24, TACTULA_CAP_LOCAL_SOUND_OUTPUT=1u<<25, TACTULA_CAP_GLOBAL_STATUS=1u<<26, TACTULA_CAP_VOICE_ORB=1u<<27, TACTULA_CAP_ASSIST_PAIRING=1u<<28, TACTULA_CAP_MQTT_STATE=1u<<29, TACTULA_CAP_NOTIFICATION_REPEAT=1u<<30
};
// NOTIFICATION_SOUND (TICK/ACTION): same as NOTIFICATION, except secondary
// is an optional sound (WAV filename, Companion alias or media URI, <=128
// bytes), not message suffix. Nonempty sound requests a chime; host notification
// outputs, global audio and night policy still apply. FIELD kind "sound"
// accepts the same text and offers the host audio catalogue in the portal.
// VOICE_ORB: optional Assist Display visual-only bridge. START opts in;
// TICK forwards widget=orb-idle|orb-listening|orb-thinking|orb-speaking|
// orb-heard|orb-reply, value=optional bounded UTF-8 caption. Host copies all
// data, expires remote state after 20 seconds, and never starts audio.
// TICK widget=orb-status returns width=phase (0 idle, 1 listen, 2 think, 3 speak).
// With ASSIST_PAIRING, height=0 MQTT, 1 awaiting satellite, 2 paired, 3 disconnected.
// Assist Display global ha_entity fields orb_satellite, orb_heard_entity,
// orb_reply_entity opt into host-owned state subscriptions; MQTT is ignored
// while a satellite is selected. No credentials or entity IDs cross the ABI.
// GLOBAL_STATUS: START registers one already registered persistent widget
// (widget=key). TICK/ACTION publishes value=compact status text (<=24 bytes),
// width=active item count (0 hides indicator). Host shows a bounded header
// indicator and opens the registered widget in its existing detail shell.
// No module-owned LVGL pointers escape; no dashboard tile is required.
// NOTIFICATION_OUTPUT (TICK/ACTION): same sound fields as NOTIFICATION_SOUND,
// unit="local", "remote", "both" or "silent"; selection=optional HA
// media_player entity (<64 bytes) for remote/both, blank uses Audio default.
// Explicit routing is chime-only, honors global audio/night policy, and does
// not change notification defaults. LOCAL_SOUND_OUTPUT capability indicates
// a supported local audio driver (not necessarily enabled). FIELD kind "media_player" offers the
// host entity cache plus manual entry, independent of module entity policy.
// NOTIFICATION_REPEAT (TICK/ACTION): same fields, unit may be blank to inherit.
// Requires has_progress=1 (persistent); width=estimated remote sound length
// in seconds (0-600, 0 means no estimate). Chime repeats until dismissed;
// silent/night settings win. Probe NOTIFICATION_REPEAT capability first.
// MQTT_STATE: START opts in, returns instance nonce in width; TICK uses widget=begin (width=command enabled, value=optional ack token, has_progress=accepted, height=ack record id),
// row (value=label, secondary=state, width=value, height=total,
// selection_index=record id, progress=original value), commit. Up to eight rows; atomic snapshot.
// Host publishes non-retained heartbeats under the module's own topic.
// Advanced Timers: begin unit=default scope, secondary=primary (1/0),
// selection_index=mirror enabled. Row unit=scope (local/room/global).
// TICK widget=mirror, selection_index=row index: returns 1 for row, 0 end,
// value=name, title=owner:instance:run, secondary=state, unit=scope,
// width=remaining, height=total, progress=original. Read-only, expires.
// ACTION widget=mirror-action, value=owner key, secondary=action, width=number:
// queues a correlated request in the next state heartbeat, not local playback.
// MQTT_COMMAND: START opts in to the configured device broker; TICK polls
// one command (1 = command, 0 = empty, -1 = unavailable). Returns widget=action,
// value=text, width=unsigned number. No broker credentials or network calls
// cross the module boundary. Commands are bounded, short-lived and not retained.
// SETTING_ENTITY (START): entity=HA domain, title=picker label, width=1..16
// selected entities. The host discovers and subscribes to saved selections.
// WIDGET_ENTITY_LIST (START, after SETTING_ENTITY and REGISTER):
// widget=registered widget key, entity=option key prefix (1..30 chars),
// title=picker label, width=maximum ordered entities (1..8). One list per
// widget, using the module's registered HA domain. Replaces its single picker.
// Options remain ordinary persisted string entries: prefix0 .. prefix7.
// WIDGET_ENTITY_AT (RENDER/ACTION): entity=same prefix, selection_index=0..limit-1.
// Returns 0 and value=validated entity ID or empty; -1 for invalid/unsupported.
// List entries are not implicit HA subscriptions. Snapshot/proxy APIs can use
// them; modules must not assume cached HA state exists for every list entry.
// ENTITY_POLICY (START, after SETTING_ENTITY and FIELD):
// widget=optional registered global ha_entity field key for inherited default;
// entity=optional attribute name that must be an array for discovery.
// Empty widget selection inherits the current field value. No module ID special case.
// FIELD kind ha_entity: secondary=HA domain, value=empty or matching entity.
// HA_ATTRIBUTE_REGISTER (START): widget=attribute name, entity=optional object
// member, width=0 scalar or 1 array. Member allowed only for arrays. At most
// four projections per module; names <=31 chars. Only selected entities cached.
// Optional progress=1..512 UTF-8 byte limit (default 128).
// HA_ATTRIBUTE_READ (RENDER): same widget/entity/width; selection_index=0..49.
// 1=value, 0=initial data pending, -1=missing/unavailable, -2=end.
// value=UTF-8 <=128 bytes, height=row count.
// HA_ATTRIBUTE_READ_CHUNK: same request plus progress=byte offset; returns
// progress=total UTF-8 bytes and value=next complete UTF-8 chunk, height=row count.
// Global cache limited to 32 projections, allocated in PSRAM only on request.
// HA_MUSIC_REQUEST (ACTION): entity=selected Music Assistant player,
// widget=playlist|album|artist|track|radio|queue|search|search_artist|
// search_album|search_track|search_playlist|search_radio, value=optional library search,
// width=offset, has_progress=1 favourites only, progress=1 recently played.
// Returns 0 accepted, -1 unavailable/invalid, -2 busy, -3 low memory,
// -4 context refused, -5 player refused, -6 disconnected. One host-owned page.
// HA_MUSIC_ROW (RENDER): entity=same player, selection_index=0..11.
// 0 pending, 1 row, -2 end, -1 failed. value=exact URI (empty if too long),
// secondary=name, secondary_title=artist, height=number of rows, width=offset.
// Queue is read-only. Network work is host-owned and off the UI task.
// HA_MUSIC_PLAYER (library RENDER/ACTION): empty entity enumerates configured
// players (selection_index 0..15, widget selection first); nonempty entity
// validates that target against the same set. 0=allowed, -1=end/not allowed.
// Returns entity=id, title=friendly name, value=cached state or unavailable.
// Selection is library-local; no saved configuration or other widget changes.
// Explicit detail surfaces allow only the inherited player.
// HA_MUSIC_BROWSE (library RENDER): probe with configured entity, 0=supported.
// ACTION: widget=browse_album|browse_artist, value=exact library URI,
// width=offset, has_progress=progress=0. Same statuses/rows as HA_MUSIC_REQUEST.
// HA_MUSIC_ROW additionally returns a positive page token in progress.
// HA_MUSIC_THUMBNAIL (library RENDER): entity=player, value=exact row URI,
// selection_index=row index, width=row offset, progress=page token.
// Probe with selection_index=UINT32_MAX. Otherwise attaches a 40x40 RGB565
// thumbnail to the image at root child 3 / row child index / child 4.
// 1=attached, 0=pending/not visible, -1=unavailable. Never accepts a URL.
// One worker, one bounded page cache, no module pointers in workers.
// HA_STATE (RENDER/ACTION): entity=selected entity ID. Cached state only.
// Returns 0=ready, 1=waiting for initial data, -1=unavailable/invalid.
// Returns value=state, title=friendly name, unit=unit, width=state revision.
// For climate: secondary=temperature,current_temperature,target_temp_low,
// target_temp_high,min_temp,max_temp,target_temp_step (comma-separated floats,
// nan for absent); secondary_title=hvac_action, icon=comma-separated hvac_modes.
// Returns -1 when unselected, disconnected or unavailable. No network request.
// HA_MEDIA_ATTRIBUTE (RENDER/ACTION): entity and selection must match the
// selected media_player. widget selects title, artist, album, app, source,
// source_at, picture or playback. source_at uses selection_index.
// Text returns in value; oversized values fail rather than being truncated.
// playback: secondary=position,duration; value=volume,mute,shuffle;
// progress=supported features, width=state revision, height=position sample
// age in milliseconds, title=repeat mode.
// MEDIA_OUTPUT_AT (RENDER): for a media-player module popup only, enumerate
// the host's bounded snapshot of accessible configured player tiles by
// selection_index. Returns entity ID in value, friendly name in title.
// MEDIA_OUTPUT_SELECT (ACTION): select the same snapshot index. Host rechecks
// access, updates the popup target only, and preserves the original tile PIN.
// Other media entity detail popups cannot change targets. No playback transfer.
// HA_NEWS_ENTRY (RENDER): selected sensor only, selection_index=0..9.
// Returns 1=entry, -1=unavailable, -2=end. value=title, secondary=summary,
// secondary_title=published, width=entry count. Bounded UTF-8 text, no network I/O.
// HA_MEDIA_ARTWORK (RENDER): selected entity, width/height 1..320; host
// fetches current artwork asynchronously. Poll via camera_poll, one job per module.
// HA_WEATHER_ATTRIBUTE (RENDER/ACTION): selected weather entity; widget selects
// temperature, apparent_temperature, humidity, wind_speed, wind_gust_speed,
// pressure, visibility, uv_index, dew_point, precipitation_probability or wind_bearing.
// Returns value=numeric text, unit=reported unit, width=state revision.
// Missing/nonfinite attributes return -1; no network request or forecast data.
// HA_WEATHER_FORECAST (RENDER): selected weather entity, widget="hourly" or "daily",
// selection_index=0..7. Returns 1=point, 0=loading, -1=unavailable, -2=end.
// Point: title=ISO datetime, icon=condition, value=temperature, secondary=low,
// secondary_title=rain probability, unit=temperature unit. Numbers rounded to whole units.
// Host queues asynchronous, bounded, rate-limited requests on the existing HA socket.
enum { TACTULA_X_HA_CALENDAR_EVENTS=64 };
// HA_CALENDAR_EVENTS (RENDER, selected calendar entity only):
// width=start YYYYMMDD, height=exclusive end YYYYMMDD (device local dates,
// max 42 days), selection_index=0..47. The host queues a bounded asynchronous
// authenticated read and caches its result. Returns 1=row, 0=loading,
// -1=unavailable/invalid, -2=end (including a successfully empty range).
// On 1/-2: width=row count, height=flags (bit 0 stale, bit 1 incomplete).
// On 1: title=start, secondary_title=exclusive end (local ISO timestamp, or
// YYYY-MM-DD for all-day events); value=summary; secondary=location.
// No token, raw JSON, description, or network pointer crosses the ABI.
enum { TACTULA_CALENDAR_STALE=1u, TACTULA_CALENDAR_INCOMPLETE=2u, TACTULA_CALENDAR_MAX_EVENTS=48u };
// WEATHER_ARTWORK (RENDER): selection_index=direct icon label child, icon=HA condition,
// width=16..64 pixels, has_progress=1 to animate or 0 to hide; height=RGB+1,
// zero preserves legacy white. Host reuses existing
// SD outline artwork; returns -1 when missing/unsupported, caller uses static glyph.
// BIND_ARC (CREATE/REPAINT): width=direct child index, height=action ID base
// (1..UINT32_MAX-1000). Host owns the callback, arc range 0..1000.
// ACTION on release = base + final arc value; lost presses cancel.
// ARC_DRAG (RENDER): returns has_progress=1 while dragging, progress=0..1000.
// selection_index=0 primary control, 1 secondary control (detail surfaces).
// Sliders and arcs supported; existing PIN-gated action dispatch applies.
// DETAIL_REGISTER (START): widget=registered persistent renderer, value=optional
// JSON widget options for its detail view. The SETTING_ENTITY domain determines
// eligible HA tiles. Host opens/owns the modal and gates actions by source tile PIN.
// The detail entity is already subscribed by the source tile; no extra selection
// slot is required. One provider per entity domain; no guessed sensor mapping.
// DETAIL_CONTEXT (RENDER/ACTION): returns 0 for a detail surface, -1 otherwise.
// Detail renderers reserve the top right 44px (64px large) for the host close button.
// DETAIL_OPEN (RENDER/ACTION): widget=own registered persistent renderer key.
// On RENDER, probes availability (0 if eligible); does not open anything.
// On ACTION, requests the host detail modal after the ELF call returns.
// No DETAIL_REGISTER/domain provider registration is needed. The source must
// be an entity-backed non-detail widget and the host inherits its selection;
// exchange.entity/selection/options are NOT used to choose the target.
// The source tile's PIN/visibility and modal lifecycle remain host-controlled.
// Only one request per action is accepted; no nested detail modals.
// Older hosts return -1. The API struct and ABI version are unchanged.
// HA_SERVICE_DEFERRED (ACTION): same fields as HA_SERVICE, width=delay ms
// (1..1000). Coalesce unsent calls for the same domain/service/entity; host
// retains the accepted action across popup close. No replay on disconnect.
// HA_SERVICE_SUPERSEDE (ACTION): same as HA_SERVICE, secondary names a
// deferred service to replace on the same target/domain, atomically with
// queueing the new immediate action. Already sent commands are not cancelled.
// HA_SERVICE_REFRESH (ACTION): same fields as HA_SERVICE, width=defer ms
// (0..1000), secondary=optional superseded service (immediate only),
// height=one-shot entity refresh delay after successful service (5000..30000 ms).
// Refresh is coalesced per target, cancelled by newer calls and never replayed.
// TIME: entity = "local", "utc", or signed UTC offset in minutes (-720..840).
// Returns -1 until clock is synchronised. width=hour, height=minute,
// progress=second, has_progress=milliseconds, selection_index=weekday (Sun=0).
// value=YYYY-MM-DD, secondary=HH:MM:SS, unit="12" or "24" (core preference).
// Widget option values "@color" permit "auto" or #RRGGBB via a colour picker.
// Vector surface: BEGIN, ADD up to 96 commands, END, during RENDER only.
// ADD: entity="line"|"rect"|"text", secondary="x1,y1,x2,y2" (local inclusive
// coordinates), width=RGB, height=line width/rect radius/text font px,
// progress=opacity 0..255, value=text for text. END copies/commits the frame.
// Host owns draw callbacks and all retained data; no module pointers survive.
// Bounded duplex-audio and authenticated HA transport for a module-owned
// conversation. Only the session task may call these functions. The host
// owns the devices/sockets; the extension owns VAD, protocol and policy.
// The configuration is a snapshot, valid only until the callback returns.
typedef struct {
  uint32_t size, continuous, mic_test, pga, boost_db, idle_sec, end_pause_ms, chimes;
  char pipeline[40], wake_sound[96], end_sound[96];
  // Optional append-only identity snapshot, gated by size. MQTT discovery ID,
  // not the Home Assistant registry UUID; the voice provider resolves it.
  char mqtt_identifier[32];
  // Optional: publish the response instead of playing local TTS. Cues stay local.
  uint32_t external_reply;
  // Optional unsolicited announcement, copied by the host into this snapshot.
  // Nonempty text means playback-only: never start STT, wake/end cues or VAD.
  char announcement_text[1025];
} tactula_session_config;
typedef void (*tactula_session_ws_event)(uint32_t kind,const char* bytes,size_t size);
typedef struct {
  uint32_t size;
  int (*cancelled)(void);
  void (*sleep_ms)(uint32_t);
  void (*report)(uint32_t state,const char* user,const char* reply,const char* error,
                 uint32_t turns,uint32_t up,uint32_t down);
  void (*event)(const char*);
  int (*audio_start)(uint32_t pga,uint32_t boost);
  void (*audio_stop)(void);
  int (*audio_running)(void);
  void (*capture)(uint32_t);
  int (*pop)(int16_t*,float*);
  float (*floor)(void);
  int (*floor_ready)(void);
  uint32_t (*queued)(void);
  uint32_t (*room)(void);
  size_t (*push)(const int16_t*,size_t);
  void (*flush)(void);
  uint32_t (*last_play_ms)(void);
  // Copies/loads a short audio asset; caller releases returned PSRAM.
  int16_t* (*load_cue)(const char*,size_t*);
  void (*cue_status)(uint32_t rising,const char*,const char*,size_t);
  // Authenticated HA socket. Events: 1 connected, 2 disconnected, 3 text,
  // 4 error. The callback runs synchronously within ws_poll only.
  int (*ws_open)(void);
  void (*ws_poll)(tactula_session_ws_event);
  int (*ws_send)(uint32_t binary,const void*,size_t);
  void (*ws_close)(void);
  // HA-relative HTTP; POST response is copied, GET opens a streaming body.
  int (*http_post)(const char*,const char*,char*,size_t);
  int (*http_get)(const char*);
  int (*http_read)(void*,size_t);
  void (*http_close)(void);
  // Optional bounded, non-retained response handoff through the device MQTT worker.
  // Returns 1 if queued, 0 if unavailable; no retry/replay on reconnect.
  int (*publish_reply)(const char* text,size_t length);
} tactula_session_api;
typedef void (*tactula_session_run)(const tactula_session_api*,const tactula_session_config*);
// Module-owned settings schema and policy, host-owned persistence.
typedef struct {
  uint32_t size,version,enabled,cutoff,window,step,arena,continuous;
  char wake_sound[96],end_sound[96];
} tactula_voice_preferences;
typedef struct {
  uint32_t size;
  int (*load)(tactula_voice_preferences*); // 1 current, 2 legacy, 0 missing, -1 invalid
  int (*store)(const tactula_voice_preferences*);
  int (*validate_sound)(const char*,char*,size_t);
} tactula_voice_settings_api;
// op 2 is an optional capability probe (return 0 if MQTT voice controls and
// external reply handoff are supported; must not modify preferences/storage).
// op 3: optional probe for playback-only MQTT announcements (same contract).
typedef int (*tactula_voice_settings_control)(const tactula_voice_settings_api*,
  uint32_t op,uint32_t listening,tactula_voice_preferences*,char*,size_t);
typedef struct {
  uint32_t abi, size, event;
  int (*register_widget)(const char* id,const char* title,const char* icon,const char* entity);
  int (*read_sensor)(const char* entity,char* out,size_t capacity);
  int (*publish_text)(const char* value);
  tactula_native_exchange* exchange;
  int (*exchange_call)(uint32_t operation);
  // Append-only: available during RENDER only. Parent is host-owned LVGL object.
  // Render synchronously; no callbacks or borrowed module memory may survive.
  void* render_parent;
  uint32_t render_width, render_height;
  // Persistent renderers must resolve children from render_parent on each call.
  // Never retain LVGL object pointers across calls or dashboard rebuilds.
  uint32_t render_phase;
  uint32_t action_id;
  // Bind an action ID to a child of the current render parent. CREATE/REPAINT only.
  int (*bind_click)(void* child,uint32_t action_id);
  // One asynchronous camera request per module. Poll copies RGB565 into caller memory.
  int (*camera_request)(const char* entity,uint32_t width,uint32_t height);
  int (*camera_poll)(uint16_t* pixels,size_t pixel_capacity);
  // Generic bounded LAN HTTP GET. Poll copies bytes into caller memory.
  int (*http_get)(const char* url);
  int (*http_poll)(void* bytes,size_t capacity,size_t* length);
  // Host-owned MQTT/TLS sessions. All strings and payloads are copied.
  // ca_pem is required for TLS unless allow_unverified is explicitly set.
  // Returns a positive session ID, or -1. Status: 0 connecting, 1 online, -1 offline.
  int (*mqtt_open)(const char* host,uint16_t port,const char* client_id,
                   const char* username,const char* password,const char* ca_pem,
                   uint32_t allow_unverified);
  int (*mqtt_status)(int session);
  int (*mqtt_subscribe)(int session,const char* topic);
  int (*mqtt_publish)(int session,const char* topic,const void* payload,size_t length);
  // Poll: 1 copied, 0 empty, -1 invalid, -2 buffer too small; lengths returned.
  int (*mqtt_poll)(int session,char* topic,size_t topic_capacity,
                   void* payload,size_t capacity,size_t* length);
  int (*mqtt_close)(int session);
  // One bounded TLS request/response job; response length is exact.
  int (*tls_exchange)(const char* host,uint16_t port,const char* ca_pem,
                      uint32_t allow_unverified,const void* request,size_t request_length,
                      size_t response_length);
  int (*tls_poll)(void* bytes,size_t capacity,size_t* length);
  // Host-owned RGB565 image. Copies pixels; NULL clears the existing image.
  int (*image_set_rgb565)(void* image,const uint16_t* pixels,uint32_t width,uint32_t height);
  // Asynchronous JPEG decode, then poll with camera_poll (shared camera slot).
  int (*jpeg_decode)(const void* jpeg,size_t length,uint32_t width,uint32_t height);
  // One persistent TLS byte stream per module. Poll reads ordered chunks.
  int (*stream_open)(const char* host,uint16_t port,const char* ca_pem,uint32_t allow_unverified);
  int (*stream_status)(void);
  int (*stream_write)(const void* bytes,size_t length);
  int (*stream_read)(void* bytes,size_t capacity,size_t* length);
  int (*stream_close)(void);
  // Shared design system; font pointers are borrowed from firmware.
  int (*theme_get)(tactula_native_theme* out);
  uint32_t (*theme_colour)(uint32_t ocean_rgb);
  const void* (*theme_font)(uint32_t pixels);
  const void* (*theme_icon)(const char* name,uint32_t pixels,uint32_t* codepoint);
  // Voice provider bridge (Waveshare P4, ABI 1 append-only).
  // START/ACTION: model_read(nullptr,0,settings) gives size; subsequent read
  // copies current uploaded model into caller buffer. settings: cutoff, window,
  // feature step ms, manifest arena bytes. No host pointer escapes.
  int (*wake_model_read)(void* bytes,size_t capacity,uint32_t settings[4]);
  // Start/stop explicit module listening, never coexist with core wake listener.
  int (*wake_listen)(uint32_t enable);
  // AUDIO: copy a 60 ms mono 16 kHz frame; returns samples, 0 empty, -1 error.
  // Epoch changes on discontinuity/preemption; reset streaming state then.
  int (*wake_frame)(int16_t* pcm,size_t capacity,uint32_t* epoch,uint32_t* dropped);
  // AUDIO: hand off detected wake word to existing host Assist session.
  int (*wake_detected)(uint32_t epoch);
  // Module-only wake listener: persisted preference, 0 off / 1 on.
  // Read in START/TICK/ACTION; write from ACTION only, no worker callbacks.
  int (*wake_preference)(void);
  int (*wake_set_enabled)(uint32_t enabled);
  // MODEL_VALIDATE: wake_model_read copies the candidate upload, not stored model.
  // Report 1 valid / 0 invalid; no bytes or pointers retained by host.
  int (*wake_validation_result)(uint32_t valid);
  // START only (P4): register one PCM-only callback in this ELF. The host
  // invokes it on its audio worker after wake_listen(1), never on the UI loop.
  // Return 1 for detection, 0 for no detection, negative for inference error.
  // PCM is borrowed for the call only; no UI, filesystem or host API calls.
  // wake_listen(0) joins the worker before returning; STOP must free model
  // state only after that join. All other callbacks stay on the main loop.
  int (*wake_worker_register)(int (*process)(const int16_t*,size_t,uint32_t,uint32_t));
  // START only: register a session implementation, joined before ELF unload.
  int (*session_register)(tactula_session_run);
  int (*voice_settings_register)(tactula_voice_settings_control); // START only; op 0 load, op 1 commit
} tactula_native_api;
#ifdef __cplusplus
}
#endif
