# Notifications

Tactula retains its existing MQTT Message notify entity. Companion is not required. Configure defaults under **Notifications** in the web portal. The default is a six-second auto-dismiss message. Choose 3–120 seconds, persistent by default, screen wake, night respect and optional one-shot audio using the independent outputs set under Notifications.

Home Assistant example (replace the entity ID with your device's actual Message entity; all examples below use Developer Tools > Actions in YAML mode):

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_office_message
data:
  message: '{"title":"Front door","message":"The front door is open.","persistent":true,"severity":"warning","id":"front_door"}'
```

Plain text uses device defaults. JSON supports title (64 bytes before font sanitising), message (200 bytes), severity (info/success/warning/error), persistent (boolean) and id (48 bytes). Keep the complete MQTT message within 600 bytes. The existing topic is unchanged. To update a pending notification, send the same id. To remove it remotely, send `{"action":"dismiss","id":"front_door"}`. Do not retain MQTT command messages.

Up to eight pending messages and eight recent dismissed messages are held in RAM. If full, the oldest waiting transient is replaced; if all waiting items are persistent, new messages are dropped and logged. Persistent means until dismissed during this boot, not disk storage. Quick settings > Alerts opens recent history. Countdown alarms take precedence over notification cards. New notifications wait for other modals, PIN prompts, firmware/system screens and active gestures. A notification temporarily exits a visible photo frame and holds it off while notifications are pending. After the final dismissal (manual, timeout or remote), the frame restarts immediately without waiting for the idle timeout. A manually started frame resumes as manual, an automatic frame resumes as automatic. This does not change saved settings or guarantee the same photograph. Manual screen-off or night blackout cancels the automatic return. A dark display still respects the wake and night settings. Night respect prevents notification-triggered wake or audio during night mode. Ordinary notification audio plays once, using configured outputs. Advanced Timers can explicitly request a repeating chime for a persistent alert; it repeats until dismissal, with a gap between clips. Only the presented front alert repeats; waiting alerts sound when presented. Silent/night and master audio controls remain authoritative. Remote sound may interrupt music in normal playback mode.

If an active notification is interrupted by pairing, a firmware prompt, countdown expiry or the screen switching off, it remains pending and resumes with its remaining visible timeout. History does not survive restart.

## Presentation and per-message overrides

![notification on Tactula ESP32-P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/notification-p4.jpg)



Choose a default presentation in Notifications: bottom sheet (existing), top banner, full screen or compact toast. All share the same queue and history. Compact presentations do not dim the dashboard, but retain the modal input guard until dismissed. Persistent toast requests use a banner.

Optional JSON fields:

| Field | Value |
|---|---|
| style | sheet, banner, fullscreen or toast (look is an alias) |
| timeout | 3–120 seconds; 0 means persistent. A positive value makes the message transient unless persistent is explicitly true. |
| silent | true suppresses all notification audio; false permits the selected audio behaviour. |
| wake | true or false overrides the device wake default. Night respect, explicit screen-off and night blackout take precedence. |
| icon | MDI icon name, e.g. mdi:door-open; unknown or unavailable icons can use a fallback symbol. |
| color | #RRGGBB accent colour, overrides severity colour. |

Example:

```json
{"id":"laundry","title":"Washing machine","message":"Your washing is ready.","severity":"success","style":"banner","timeout":15,"silent":true,"wake":false,"icon":"mdi:washing-machine","color":"#81C784"}
```

The local REST endpoint accepts the same plain-text or JSON payload using POST /api/deck/notify. It uses the existing web portal authentication when configured. A successful response means accepted into the queue (or dismissal processed), not necessarily displayed yet. Payloads are limited to 600 bytes. Example:

```bash
curl -X POST http://DEVICE_IP/api/deck/notify -H 'Content-Type: application/json' -d '{"title":"Test","message":"Silent alert","style":"banner","silent":true}'
```

## Custom sounds

The Audio page manages local WAV files, speaker settings and the default Home Assistant media player. Remote audio is available on S3 and P4 and can be disabled globally. Choose **Playback mode** in Audio: **Normal playback** (the default, preserving existing behaviour) or **Announcement**. Announcement sends Home Assistant `media_player.play_media` with `announce: true` for remote sounds, including Advanced Timers, countdowns and Play via HA previews. Compatible players such as native Sonos can duck/resume their current media. Player support is required; Tactula does not implement its own music restoration or volume override. Local audio and TTS service routing are unchanged. Leave media player overrides blank under Notifications or Time to inherit the Audio default. Existing explicit player settings are retained on upgrade. Notifications and Time have independent sound selections. Existing notification outputs inherit the previous timer outputs on upgrade. Enable notification audio and the appropriate output under Notifications. A JSON sound value can override the default with an uploaded WAV filename (local S3 or remote on either board) or a media-source:// or HTTP(S) URL (remote). The optional player field overrides the configured remote media player. WAV filenames can play through either or both enabled outputs; URLs use remote audio only; silent and night restrictions take precedence. Example: {"title":"Doorbell","message":"Someone is here","sound":"doorbell.wav","silent":false}. Remote example: {"title":"Laundry","message":"Finished","sound":"media-source://media_source/local/laundry.mp3","player":"media_player.office"}. The entire payload is limited to 600 bytes.

Uploaded WAV files are available on S3 and P4. Remote playback uses a short-lived, random, file-specific HTTP URL issued by the device. No portal password is included; the media player (or Home Assistant, depending on its integration) must be able to reach the device's LAN IP over HTTP. The URL expires after ten minutes, is not intended for public sharing and is regenerated on timer replay. Audio library management still requires portal authentication when enabled. Select a WAV filename in the remote sound fields or use Play via HA in Audio to test the saved default player.

## Companion audio

Paired devices refresh the authenticated Companion catalogue in a background task approximately once per minute. Unique aliases resolve to the existing Home Assistant media-source URI before a device-hosted WAV is considered. Explicit media URLs still work. Ambiguous aliases fall back to local WAVs or the configured notification default; select a specific Companion URI to disambiguate. The Audio page lists Companion sounds and previews them using the saved default HA player. Time and Notifications accept the same catalogue URIs. The Companion delivery listener must be enabled, and local speaker playback still requires a WAV on the device. No network catalogue lookup is performed while displaying a notification. The first catalogue refresh may take a few seconds after pairing; use Audio > Refresh sounds after uploading.

## Spoken notifications

Enable Home Assistant remote audio and TTS in Audio, select a `tts.*` provider and save. Test speech uses the saved settings. Notifications offers sound only, speech only, or sound followed by speech. The existing Play a notification sound checkbox controls the default chime. `"tts":true` reads the message, `"tts":"Custom announcement"` overrides it, `"tts":false` disables speech. `"chime":false` suppresses the chime, and `"chime":true` requests it using configured outputs. Silent and night settings override both. A bounded queue sequences speech independently of visual dismissal. Chime completion uses subscribed player state or known duration; if completion cannot be established within the timeout, speech is skipped rather than interrupting playback. No Companion dependency; shared sounds can supply their measured duration. Announcement playback relies on the player's own resumption support. When sequencing a remote announcement chime before speech, a measured duration is required; otherwise the speech is skipped rather than risking interruption. Repeating countdown announcements also require a measured duration (or one playback is requested).

Set the optional Voice identifier under Audio > Text-to-speech to pass `options.voice` to Home Assistant (for example, a custom Piper voice). Leave it empty for the provider default. Set Language separately if required by the selected voice. Both test speech and notifications use these saved settings.

### Set up TTS

1. In **Audio**, enable remote audio and choose a default Home Assistant media player.
2. Under **Text-to-speech**, enable TTS and select a `tts.*` provider, for example `tts.piper`.
3. Optionally set Voice (the provider's exact voice identifier, e.g. `en_GB-alan-medium` if installed), Language (e.g. `en_GB` for a compatible Piper voice), and a TTS media player override. Leave Voice and Language blank for provider defaults.
4. Save Audio settings, then press **Test speech**. Cache generated speech is optional.
5. In **Notifications**, choose Sound only, Speech only or Sound then speech. For chimes, enable Play a notification sound and select the local S3 or Home Assistant output and sound. Optionally enable reading the title before the message.

An explicit `player` in the payload overrides both remote chime and speech players. Otherwise, chime uses the Notifications player or Audio default, and speech uses the TTS override or the chime player. Explicit `chime: true` requests a configured sound even when the default mode is Speech only. It does not enable an output that is disabled. Explicit `tts: true` requires TTS enabled under Audio; it cannot bypass the global remote audio switch. The title option applies only when reading the displayed message, not custom speech. No TTS voice or language override is accepted in the payload; these are saved Audio settings.

## Complete JSON field reference

| Field | Type and behaviour |
|---|---|
| action | String: show (default) or dismiss (requires id). |
| id | String, maximum 48 bytes. Replace or dismiss a pending message. |
| title | String, defaults to Notification; truncated to 64 bytes before sanitising. |
| message | Required nonempty string for show; display text is limited to 200 bytes. |
| severity | info (default), success, warning or error; other values become info. |
| style | sheet, banner, fullscreen (full alias) or toast. look is an alias for style. |
| persistent | Boolean, defaults to device setting; persists until dismissal in RAM only. |
| timeout | Integer 0 or 3–120 seconds; 0 is persistent; positive overrides default persistence unless explicitly true. |
| silent | Boolean; true suppresses chime and speech. |
| wake | Boolean; overrides wake default subject to night and manual screen restrictions. |
| icon | MDI icon string, maximum 64 bytes. |
| color | String, #RRGGBB accent colour. |
| sound | String, up to 512 bytes: WAV filename, Companion WAV/MP3 alias or media-source/HTTP(S) URI. |
| player | Home Assistant media_player.* entity ID, maximum 80 bytes; overrides remote output. |
| tts | Beta.8: boolean or nonempty custom spoken text; omitted inherits audio mode. |
| chime | Beta.8: boolean; omitted inherits default chime setting and mode. |
| repeat_chime | Boolean, default false. Requires a persistent notification; chime-only, repeating until dismissal. |
| repeat_duration_ms | Optional estimated remote sound length (0–600000 ms), used only if measured duration is unavailable. Zero with unknown duration plays once. |

The entire payload must fit within 600 bytes. JSON booleans must not be quoted. Use short messages; unsupported glyphs may be sanitised. Persistent toast is displayed as a banner. Normal remote playback may replace music. Announcement mode delegates music resumption to the media player; Tactula does not restore volume itself.

## Home Assistant notification examples

Each example is a complete action for **Developer Tools > Actions > YAML mode**. Replace `notify.tactula_message` with your actual device Message entity, and replace example player IDs, URLs and sound filenames with your own. For sound or speech examples, configure the relevant outputs first. Fields may be combined; there is no need for a separate automation for each presentation.

### Plain text

Uses the saved presentation, duration and audio defaults.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    The washing machine has finished.
```

### Standard bottom sheet

An informational notification with a ten-second timeout.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Reminder","message":"Put the bins out tonight.","style":"sheet","severity":"info","timeout":10}
```

### Top banner

A success alert with an MDI icon.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Laundry","message":"Cycle complete.","style":"banner","severity":"success","icon":"mdi:washing-machine","timeout":10}
```

### Full screen

An error alert requiring dismissal.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Connection lost","message":"Check the network connection.","style":"fullscreen","severity":"error","persistent":true,"silent":true}
```

### Compact toast

A brief silent status message.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Lights","message":"All lights switched off.","style":"toast","timeout":4,"silent":true}
```

### Persistent warning

Remains pending until dismissed; uses a stable ID.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"id":"front_door","title":"Front door","message":"The front door is open.","style":"banner","severity":"warning","persistent":true,"icon":"mdi:door-open"}
```

### Persistent using timeout zero

A zero timeout also makes the notification persistent.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"id":"garage","title":"Garage","message":"Garage door is open.","timeout":0,"style":"sheet"}
```

### Replace an existing notification

Send the same ID to update a pending notification.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"id":"front_door","title":"Front door","message":"The door is still open.","severity":"warning","style":"banner","persistent":true}
```

### Dismiss by ID

Removes a pending notification remotely.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"action":"dismiss","id":"front_door"}
```

### Custom icon and colour

An explicit colour overrides the severity accent.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Weather","message":"Rain expected later.","style":"banner","icon":"mdi:weather-rainy","color":"#42A5F5","timeout":12}
```

### Do not wake the screen

Waits until the display is awake; no audio.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Update","message":"Backup completed.","wake":false,"silent":true,"timeout":6}
```

### Request screen wake

Requests wake subject to night and manual-off restrictions.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Doorbell","message":"Someone is at the door.","wake":true,"style":"banner","timeout":15}
```

### Silent notification

Suppresses both chime and speech, even if requested.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Quiet reminder","message":"Meeting in five minutes.","silent":true,"tts":true,"chime":true}
```

### Default sound only

Uses configured chime outputs and disables speech.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Timer","message":"Time to check dinner.","tts":false,"chime":true}
```

### Uploaded WAV sound

Upload doorbell.wav in Audio first; use configured local S3 or remote outputs.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Doorbell","message":"Someone is at the door.","sound":"doorbell.wav","tts":false,"chime":true}
```

### Companion shared sound

Upload laundry.mp3 in Companion first; the unique alias resolves to HA media.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Laundry","message":"Washing complete.","sound":"laundry.mp3","tts":false,"chime":true}
```

### Home Assistant media URL

Use a file present in Home Assistant media and an actual player entity.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Reminder","message":"Dinner is ready.","sound":"media-source://media_source/local/dinner.mp3","player":"media_player.living_room","tts":false,"chime":true}
```

### HTTP sound URL

Replace the example URL with a reachable audio file.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Reminder","message":"Dinner is ready.","sound":"https://example.com/dinner.mp3","tts":false,"chime":true}
```

### Speech only

Reads the notification message using the saved TTS provider and voice.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Front door","message":"Someone is at the front door.","tts":true,"chime":false,"style":"banner"}
```

### Custom spoken text

The screen shows a short message; the speaker reads the longer text.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Laundry","message":"Cycle complete.","tts":"The washing machine has finished. Please empty it.","chime":false}
```

### Chime followed by speech

Plays the selected sound first, then reads the message.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Doorbell","message":"Someone is at the front door.","sound":"doorbell.wav","tts":true,"chime":true,"style":"banner","timeout":15}
```

### Chime followed by custom speech

Uses a shared Companion sound and a custom announcement.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Laundry","message":"Cycle complete.","sound":"laundry.mp3","tts":"The washing machine has finished its cycle.","chime":true,"style":"banner"}
```

### Override the announcement player

Uses the specified HA player for remote chime and speech.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"title":"Kitchen","message":"Dinner is ready.","player":"media_player.kitchen","tts":true,"chime":false}
```

### Explicit show and style alias

The optional show action and look alias are also supported.

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_message
data:
  message: >
    {"action":"show","title":"Reminder","message":"Time for a break.","look":"full","timeout":8}
```

## REST and MQTT examples

The same payloads are accepted through the local authenticated REST endpoint. With web portal authentication enabled, curl prompts for the admin password:

```bash
curl -u admin -X POST http://DEVICE_IP/api/deck/notify \
  -H 'Content-Type: application/json' \
  -d '{"title":"Doorbell","message":"Someone is at the door.","tts":true,"chime":true}'
```

For raw MQTT, publish the JSON or plain text to the device's Message command topic discovered by Home Assistant. Find the exact topic in your MQTT discovery configuration; do not retain command messages. For example, in Developer Tools > Actions, replace the topic placeholder with the actual command topic:

```yaml
action: mqtt.publish
data:
  topic: "REPLACE_WITH_DEVICE_MESSAGE_COMMAND_TOPIC"
  payload: '{"title":"Test","message":"MQTT notification","style":"toast","silent":true}'
  retain: false
```

## Troubleshooting

- No notification: verify the correct notify entity, enable Notifications and check the MQTT connection. The message may be waiting for the display or a higher-priority modal.
- No speech: save Audio settings, verify the TTS provider and media player, use Test speech and check silent/night settings. The provider must support the selected voice and language.
- No chime: enable a local or remote notification output, select a valid sound and check that Home Assistant or the media player can reach the audio source. Use Play via HA in Audio for a remote preview.
- Chime plays but no speech: check Debug for playback/service timeouts. A media player that does not report completion and has no usable duration can prevent safe sequencing; try a short local WAV or Companion sound with measured duration.
- Shared sound not found: verify Companion v0.8.7 or later, pairing and the delivery listener, then refresh the sound catalogue. Use the exact media URI for duplicate aliases.
