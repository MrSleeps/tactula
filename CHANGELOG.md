# Changelog

## v3.1.0

- Added ordered Home Assistant entity lists to the Dashboard editor. Compatible extension widgets can select multiple entities directly in their Properties panel, add or remove entries and change their display order.
- Each widget saves its own list and options with its dashboard layout. Single-entity widgets and existing layouts remain supported.
- The native extension SDK now exposes the list for the active widget, with capability detection for older firmware. The existing ABI and saved layout format are unchanged.
- Added the foundation for the separately installable Cameras 1.0.0 extension: single-camera snapshots, expanded views and Camera cycle widgets with independent camera lists and intervals, tap-to-skip and one-second best-effort snapshot preloading.

Cameras 1.0.0 requires Tactula 3.1.0 or newer and must be installed separately through Extensions when available in the signed catalogue. It uses Home Assistant camera entities, including compatible entities provided by Frigate; it does not stream live video or provide Frigate-specific controls. See [extension setup](docs/EXTENSIONS.md#cameras) and [v3 upgrade instructions](docs/V3_GUIDE.md).

## v3.0.0

- Board-specific unified firmware for Guition S3, Guition P4 and Waveshare 7B. Install optional native extensions from the signed catalogue; old edition-specific mirror paths remain compatible.
- Redesigned Dashboard editor with page thumbnails, searchable widget library, device preview and Properties panel; consistent portal headers and saves, theme-aware feedback and indexed icon/extension lists.
- Optional Calendar and Music Assistant alongside climate, generic media, Weather Plus, Bambu, Clock Studio, News and supported Voice Assist. Availability depends on the board and catalogue.
- Portable settings overlay, storage identity migration from `/touchdeck` to `/tactula`, separate custom and weather artwork, and verified boot migration progress with recovery protection. Existing network credentials and dashboard settings are preserved; back up before updating.
- S3 backlight restored correctly after migration. Native extension recovery remains conservative after an interrupted startup.
- P4 display and memory improvements, MQTT memory/uptime diagnostics and persistent P4 crash registers with matching ELF fingerprints.

See [v3 upgrade instructions](docs/V3_GUIDE.md) and [SD migration](docs/SD_STORAGE_MIGRATION.md). Some v2 widgets require installing a matching extension. Use only verified releases for the exact board.

## v2.0.0-beta.8

- Native Home Assistant TTS on S3 and P4, with optional custom voice, language, caching, media player and test speech.
- Sound only, speech only or chime followed by speech; custom spoken text, spoken titles and per-message tts/chime overrides.
- Independent bounded announcement queue, player state subscriptions, duration-aware sequencing and completion timeouts.
- Persist TTS and notification audio preferences in settings and backups. Companion is optional; volume restoration and music resumption are not implemented.

## v2.0.0-beta.7

- Four notification styles, individual timeouts, silent/wake overrides, MDI icons, custom colours and authenticated REST notifications.
- Dedicated Audio page, independent timer and notification outputs, shared default HA player, remote playback of uploaded WAVs and Companion sound aliases (Companion v0.8.7).
- Configurable idle page return and button-only pages; improved HTTP asset and live-screen transfer reliability.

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
