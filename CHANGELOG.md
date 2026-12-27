# Changelog

## v3.3.0 (release preparation)

- Assist Display: direct web pairing with an external Home Assistant satellite, locally animated listening/thinking/speaking orb, optional captions, configurable colours and photo frame support. Initially P4 only; see [setup](docs/ASSIST_DISPLAY.md).
- Advanced Timers: local, room and global scopes, mirrored countdowns and forwarded controls via the optional Tactula Home Assistant integration 0.2.0. External satellites can opt into room-primary routing. Only the owning display issues completion notifications.
- Audio: optional Announcement playback for Home Assistant sounds on compatible players such as native Sonos. Normal playback remains the default.
- Advanced Timers completion chimes can repeat until the persistent notification is dismissed. Night/silent settings remain authoritative, and ordinary notifications are one-shot.
- Capability-gated SDK additions for Assist Display, shared timer state and repeating chimes; matching module builds are required.

See [extensions](docs/EXTENSIONS.md), [notifications](docs/NOTIFICATIONS.md) and [the upgrade guide](docs/V3_GUIDE.md). The Waveshare 7B Echo Dot routing, Sonos announcement and repeating-alert paths have been tested; S3 and broader multi-device/hardware acceptance remain pending. Signed firmware and module availability is determined by the release catalogue.

## v3.2.0

### Dashboard capacity

- Build up to 16 pages on ESP32-S3 and 32 pages on ESP32-P4, including linked and starter pages. The dashboard editor reads the supported limit from the device.
- Larger layouts load swipe snapshots and Glass backgrounds on demand to help manage memory. Existing layouts are preserved; an uncached page may open without a swipe animation.
- Improved MQTT page selection for layouts with up to 32 pages. Back up your dashboard before downgrading or copying it to a device with a smaller page limit.

### Advanced Timers

- Added support for the separately installable Advanced Timers 1.0.0 extension on all three supported boards. It provides up to six independent named local countdowns, quick presets, custom durations, pause/resume, restart, cancel and add one minute.
- A compact stopwatch indicator in the dashboard header opens the timer manager from any dashboard page when the header is visible. Optional compact summary and Home Assistant Timer widgets are also available.
- Completion notifications can use a custom sound and independent local, Home Assistant, combined or silent output, subject to board capabilities and global audio/night settings.
- Home Assistant and other MQTT clients can start and manage local timers using non-retained commands with fresh timestamps. The built-in clock-tile countdown is unchanged.

### Firmware reliability and compatibility

- Explicit Home Assistant/MQTT firmware updates use the on-device OTA progress screen. Improved coordination of Waveshare live display DMA and firmware flash operations, including bounded framebuffer-copy retries.
- Fixed an ESP32-S3 native extension relocation boundary case that could prevent Advanced Timers from loading.
- Extended the native extension SDK for notification sounds, output routing, MQTT commands and global status widgets without changing the native ABI version.

Advanced Timers 1.0.0 requires Tactula 3.2.0 or newer in the official catalogue. Install it separately from Extensions > Discover. See [Advanced Timers setup](docs/EXTENSIONS.md#advanced-timers) and the [v3 upgrade guide](docs/V3_GUIDE.md).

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
