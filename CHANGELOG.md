# Changelog

## v2.0.0-beta.5

### Countdown timer
- Open the countdown by tapping a Clock tile or holding a Weather Clock tile.
- Use seconds and minutes presets, five-second and one-minute adjustments, and a larger countdown display.
- Start, pause, resume, add a minute or cancel; close the card while the timer continues.
- Show a visual completion alarm with a Dismiss button.
- Configure alarm outputs under Time: local S3 speaker, Home Assistant media player, or both.
- Upload and select local PCM WAV sounds on S3; detect duration automatically.
- Repeat local alarms for up to one minute; optionally repeat Home Assistant playback until dismissed using media-player state or measured duration.
- Select sounds from a paired Companion v0.8.6 catalogue or enter a custom media URI; Companion is optional.
- Optional night mute; tracked service responses and replay diagnostics.

### Home Assistant notifications
- Extend the existing MQTT Message notify entity with plain-text and JSON messages.
- Dedicated Notifications settings page with auto-dismiss duration of 3–120 seconds, persistent default, wake, night respect and optional sound.
- Titles, information/success/warning/error severity, notification IDs, replacement and remote dismissal.
- Themed notification cards and auto-dismiss progress indicator.
- Eight pending and eight recent notifications held in RAM; history under Quick settings > Alerts.
- Temporarily suspend photo frame mode and restart after the final dismissal.
- Give countdown alarms, security prompts, Companion pairing and firmware/system screens priority.
- Reuse countdown audio output settings for one-shot notification sounds.
- No Companion dependency for notification delivery.

### Connections and reliability
- Display authenticated Companion connectivity in All connections independently of the gallery source.
- Refresh configured Bambu printer connection on initial Overview load, when returning to Overview or the browser tab, and at the existing polling interval.
- Correct MQTT stream payload handling with bounded messages and add notification diagnostics.
- Preserve timer and notification settings through Screen saves and configuration backups.
- Remove temporary notification testing controls and endpoint.

### Compatibility
- Intended release variants: S3 Standard, S3 Bambu and P4 Bambu.
- Companion v0.8.6 is recommended for automatic sound selection; standalone timers and notifications remain available.
- Office S3 Bambu development testing confirmed timer playback, Companion integration and notification delivery/dismissal. Final release builds and remaining hardware checks must be completed before publication.
