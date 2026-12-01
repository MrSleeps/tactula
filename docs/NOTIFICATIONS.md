# Notifications

Tactula retains its existing MQTT Message notify entity. Companion is not required. Configure defaults under **Notifications** in the web portal. The default is a six-second auto-dismiss message. Choose 3–120 seconds, persistent by default, screen wake, night respect and optional one-shot audio using the independent outputs set under Notifications.

Home Assistant example (replace the entity ID with your device's actual Message entity):

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_office_message
data:
  message: '{"title":"Front door","message":"The front door is open.","persistent":true,"severity":"warning","id":"front_door"}'
```

Plain text uses device defaults. JSON supports title (64 bytes before font sanitising), message (200 bytes), severity (info/success/warning/error), persistent (boolean) and id (48 bytes). Keep the complete MQTT message within 600 bytes. The existing topic is unchanged. To update a pending notification, send the same id. To remove it remotely, send `{"action":"dismiss","id":"front_door"}`. Do not retain MQTT command messages.

Up to eight pending messages and eight recent dismissed messages are held in RAM. If full, the oldest waiting transient is replaced; if all waiting items are persistent, new messages are dropped and logged. Persistent means until dismissed during this boot, not disk storage. Quick settings > Alerts opens recent history. Countdown alarms take precedence over notification cards. New notifications wait for other modals, PIN prompts, firmware/system screens and active gestures. A notification temporarily exits a visible photo frame and holds it off while notifications are pending. After the final dismissal (manual, timeout or remote), the frame restarts immediately without waiting for the idle timeout. A manually started frame resumes as manual, an automatic frame resumes as automatic. This does not change saved settings or guarantee the same photograph. Manual screen-off or night blackout cancels the automatic return. A dark display still respects the wake and night settings. Night respect prevents notification-triggered wake or audio during night mode. Audio plays once, using configured notification outputs; remote sound may interrupt music.

Beta.5 development testing on S3 has confirmed notification delivery and dismissal. Final release builds and remaining hardware validation are required.

If an active notification is interrupted by pairing, a firmware prompt, countdown expiry or the screen switching off, it remains pending and resumes with its remaining visible timeout. History does not survive restart.

## Presentation and per-message overrides (beta.7)

Choose a default presentation in Notifications: bottom sheet (existing), top banner, full screen or compact toast. All share the same queue and history. Compact presentations do not dim the dashboard, but retain the modal input guard until dismissed. Persistent toast requests use a banner.

Optional JSON fields:

| Field | Value |
|---|---|
| style | sheet, banner, fullscreen or toast (look is an alias) |
| timeout | 3–120 seconds; 0 means persistent. A positive value makes the message transient unless persistent is explicitly true. |
| silent | true suppresses all notification audio; false follows the configured sound setting. |
| wake | true or false overrides the device wake default. Night respect, explicit screen-off and night blackout take precedence. |
| icon | MDI icon name, e.g. mdi:door-open; unknown or unavailable icons are omitted. |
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

The Audio page manages local WAV files, speaker settings and the default Home Assistant media player. Remote audio is available on S3 and P4 and can be disabled globally. Leave media player overrides blank under Notifications or Time to inherit the Audio default. Existing explicit player settings are retained on upgrade. Notifications and Time have independent sound selections. Existing notification outputs inherit the previous timer outputs on upgrade. Enable notification audio and the appropriate output under Notifications. A JSON sound value can override the default with an uploaded WAV filename (local S3 or remote on either board) or a media-source:// or HTTP(S) URL (remote). The optional player field overrides the configured remote media player. WAV filenames can play through either or both enabled outputs; URLs use remote audio only; silent and night restrictions take precedence. Example: {"title":"Doorbell","message":"Someone is here","sound":"doorbell.wav","silent":false}. Remote example: {"title":"Laundry","message":"Finished","sound":"media-source://media_source/local/laundry.mp3","player":"media_player.office"}. The entire payload is limited to 600 bytes.

Uploaded WAV files are available on S3 and P4. Remote playback uses a short-lived, random, file-specific HTTP URL issued by the device. No portal password is included; the media player (or Home Assistant, depending on its integration) must be able to reach the device's LAN IP over HTTP. The URL expires after ten minutes, is not intended for public sharing and is regenerated on timer replay. Audio library management still requires portal authentication when enabled. Select a WAV filename in the remote sound fields or use Play via HA in Audio to test the saved default player.

## Companion audio

Paired devices refresh the authenticated Companion catalogue in a background task approximately once per minute. Unique aliases resolve to the existing Home Assistant media-source URI before a device-hosted WAV is considered. Explicit media URLs still work. Ambiguous aliases fall back to local WAVs or the configured notification default; select a specific Companion URI to disambiguate. The Audio page lists Companion sounds and previews them using the saved default HA player. Time and Notifications accept the same catalogue URIs. The Companion delivery listener must be enabled, and local speaker playback still requires a WAV on the device. No network catalogue lookup is performed while displaying a notification. The first catalogue refresh may take a few seconds after pairing; use Audio > Refresh sounds after uploading.

## Spoken notifications (v2.0.0-beta.8 development)

Enable Home Assistant remote audio and TTS in Audio, select a `tts.*` provider and save. Test speech uses the saved settings. Notifications offers sound only, speech only, or sound followed by speech. The existing Play a notification sound checkbox controls the default chime. `"tts":true` reads the message, `"tts":"Custom announcement"` overrides it, `"tts":false` disables speech. `"chime":false` suppresses the chime, and `"chime":true` requests it using configured outputs. Silent and night settings override both. A bounded queue sequences speech independently of visual dismissal. Chime completion uses subscribed player state or known duration; if completion cannot be established within the timeout, speech is skipped rather than interrupting playback. No Companion dependency; shared sounds can supply their measured duration. Music restoration and volume overrides are not implemented.

Set the optional Voice identifier under Audio > Text-to-speech to pass `options.voice` to Home Assistant (for example, a custom Piper voice). Leave it empty for the provider default. Set Language separately if required by the selected voice. Both test speech and notifications use these saved settings.
