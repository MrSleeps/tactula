# Notifications

Tactula retains its existing MQTT Message notify entity. Companion is not required. Configure defaults under **Notifications** in the web portal. The default is a six-second auto-dismiss message. Choose 3–120 seconds, persistent by default, screen wake, night respect and optional one-shot audio using the outputs set under Time.

Home Assistant example (replace the entity ID with your device's actual Message entity):

```yaml
action: notify.send_message
target:
  entity_id: notify.tactula_office_message
data:
  message: '{"title":"Front door","message":"The front door is open.","persistent":true,"severity":"warning","id":"front_door"}'
```

Plain text uses device defaults. JSON supports title (64 bytes before font sanitising), message (200 bytes), severity (info/success/warning/error), persistent (boolean) and id (48 bytes). Keep the complete MQTT message within 600 bytes. The existing topic is unchanged. To update a pending notification, send the same id. To remove it remotely, send `{"action":"dismiss","id":"front_door"}`. Do not retain MQTT command messages.

Up to eight pending messages and eight recent dismissed messages are held in RAM. If full, the oldest waiting transient is replaced; if all waiting items are persistent, new messages are dropped and logged. Persistent means until dismissed during this boot, not disk storage. Quick settings > Alerts opens recent history. Countdown alarms take precedence over notification cards. New notifications wait for other modals, PIN prompts, firmware/system screens and active gestures. A notification temporarily exits a visible photo frame and holds it off while notifications are pending. After the final dismissal (manual, timeout or remote), the frame restarts immediately without waiting for the idle timeout. A manually started frame resumes as manual, an automatic frame resumes as automatic. This does not change saved settings or guarantee the same photograph. Manual screen-off or night blackout cancels the automatic return. A dark display still respects the wake and night settings. Night respect prevents notification-triggered wake or audio during night mode. Audio plays once, using configured timer outputs; remote sound may interrupt music.

Beta.5 development testing on S3 has confirmed notification delivery and dismissal. Final release builds and remaining hardware validation are required.

If an active notification is interrupted by pairing, a firmware prompt, countdown expiry or the screen switching off, it remains pending and its auto-dismiss timeout starts again on presentation. History does not survive restart.
