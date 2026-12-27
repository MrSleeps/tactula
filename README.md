# Tactula

![Tactula brand wordmark](web/tactula-logo.svg)

Tactula turns a supported ESP32 touchscreen into a customisable local Home Assistant dashboard. Control lights, heating, media and more; build pages with the web-based Dashboard editor and install optional extensions for specialist controls.

**[Download firmware](https://firmware.mrsleeps.uk/tactula/)** · **[Website and documentation](https://tactula.mrsleeps.uk/)** · **[GitHub Releases](https://github.com/MrSleeps/tactula/releases)**

## Tactula 3.3

- A single board-specific firmware, with installable extensions rather than separate Standard/Bambu editions.
- Redesigned web dashboard editor: page thumbnails, searchable widget library, editable canvas and properties panel.
- Signed extension catalogue with compatibility checks, updates and recovery controls.
- Calendar, Music Assistant, climate, media, Weather Plus, Bambu, News, Clock Studio and Voice Assist extensions where compatible.
- Cameras (3.1+) supports ordered Home Assistant camera lists and rotating snapshots.
- [Advanced Timers](docs/EXTENSIONS.md#advanced-timers) (3.2+) adds six independent countdowns, custom sounds, MQTT controls and optional Home Assistant Timer widgets. The 3.3-compatible update adds shared room/global timers and repeating completion alerts.
- [Assist Display](docs/ASSIST_DISPLAY.md) (3.3+, initially P4 only) mirrors an external Assist satellite with animated conversation feedback, optional captions and direct web pairing.
- [Announcement playback](docs/NOTIFICATIONS.md) supports native Sonos and other compatible media players; shared voice timers use the optional [Home Assistant integration v0.2.0](https://github.com/MrSleeps/tactula-home-assistant-integration). Module availability depends on the signed catalogue and supported board.
- Up to 16 dashboard pages on ESP32-S3 and 32 on ESP32-P4; larger layouts manage graphics caches on demand.
- Verified startup storage migration, separated custom and weather artwork, and retained settings.
- Local Home Assistant control, MQTT discovery, optional Companion galleries and device diagnostics.

## Supported hardware

| Board | Display |
| --- | --- |
| Guition JC3248W535 (ESP32-S3) | 3.5-inch, 320 × 480 |
| Guition JC8012P4A1C (ESP32-P4) | 10.1-inch, 1280 × 800 |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-7B | 7-inch, 1024 × 600 |

Check [firmware compatibility and installation](FIRMWARE_VARIANTS.md) before flashing. Choose the correct board; these images are not interchangeable. Existing Guition P4 installations must preserve the factory touch firmware.

## Install or upgrade

Start with the [v3 setup and upgrade guide](docs/V3_GUIDE.md). Back up configuration and SD contents before updating. Use the matching OTA application image for an existing device, not the full USB image. An existing storage layout may trigger an automatic migration screen; keep power connected. See [SD migration](docs/SD_STORAGE_MIGRATION.md) and [extension setup](docs/EXTENSIONS.md) for changes from v2. If the firmware installer does not yet offer a compatible stable v3 release, wait for publication rather than forcing a different image.

## Documentation

- [User guide](GUIDE.md) · [Firmware downloads and board variants](FIRMWARE_VARIANTS.md)
- [Extensions](docs/EXTENSIONS.md) · [Voice Assist](docs/VOICE_ASSIST.md) · [Assist Display](docs/ASSIST_DISPLAY.md) · [Official extension catalogue](https://github.com/MrSleeps/tactula-Extensions)
- [Tile and card reference](docs/TILES_AND_CARDS.md) · [Tile groups](docs/TILE_GROUPS.md) · [Weather clock](docs/WEATHER_CLOCK.md)
- [Companion](docs/COMPANION.md) · [Photo frame](docs/PHOTO_FRAME.md) · [Countdown timer](docs/COUNTDOWN_TIMER.md) · [Notifications](docs/NOTIFICATIONS.md) · [Security](docs/SECURITY.md)
- [Storage migration](docs/SD_STORAGE_MIGRATION.md) · [Startup migration manager](docs/BOOT_MIGRATIONS.md) · [Crash diagnostics](docs/CRASH_DIAGNOSTICS.md) · [Changelog](CHANGELOG.md)
- [v2.0.0 documentation (archive)](https://github.com/MrSleeps/tactula/tree/v2.0.0)

[Real device screenshots and gallery](https://tactula.mrsleeps.uk/gallery.html). Some screenshots show earlier versions.

## Project origin and credit

Tactula is a fork and continuation of **[TouchDeck by Rafał Stolarek (Keralots)](https://github.com/Keralots/TouchDeck)**, not an independently written replacement. The original firmware, hardware work, display engine, and some documentation, photographs and animation demonstrations come from that project. All original copyright and MIT licence notices remain in [LICENSE](LICENSE).

The name Tactula is inspired by *tactus* (touch) and *tabula* (board or writing tablet). It is a playful blend, not a literal Latin word.

For bug reports, provide the board, firmware version, relevant extension versions and logs with credentials removed. [Open an issue](https://github.com/MrSleeps/tactula/issues).
