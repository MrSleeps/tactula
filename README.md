# Tactula

![tactula brand wordmark](web/tactula-logo.svg)

Tactula is a touchscreen dashboard for Home Assistant, based on [TouchDeck](https://github.com/Keralots/TouchDeck). It runs on the Guition JC3248W535 (3.5-inch ESP32-S3) and JC8012P4A1C (10.1-inch ESP32-P4). Configure pages, controls and sensors from the web portal on the device. Home Assistant control works directly over the local WebSocket API; the optional [Tactula Companion](docs/COMPANION.md) app manages photographs and galleries centrally.

> **Project origin and credit:** tactula is a fork and continuation of **[TouchDeck by Rafał Stolarek (Keralots)](https://github.com/Keralots/TouchDeck)**, not an independently written replacement. The original firmware, hardware work, display engine, and some of the documentation, hardware photographs and animation demonstrations come from that project. tactula adds custom Home Assistant controls, a redesigned portal, Bambu support and other modifications. All original copyright and MIT licence notices remain in [LICENSE](LICENSE).
>
> This fork reflects a personal setup and may include rough edges.

### Why the name Tactula?

**Tactula** is a coined name inspired by two Latin roots: *tactus*, relating to touch (from *tangere*, “to touch”), and *tabula*, meaning a board or writing tablet. Put together, they suggest a **touch tablet** — a fitting name for a little touchscreen control panel. It is a playful blend, not a literal Latin word. The project started as a fork of TouchDeck, and the new name gives this customised version its own identity while recognising where it came from.

**Stable release: [v2.0.0](https://github.com/MrSleeps/tactula/releases/tag/v2.0.0)** · [Website and documentation](https://tactula.mrsleeps.uk/) · [Firmware installer](https://firmware.mrsleeps.uk/tactula/)

**Install:** download the appropriate Standard or With Bambu firmware from [Tactula Releases](https://github.com/MrSleeps/tactula/releases). Use the full image for first-time USB installation or the matching OTA image to update an existing compatible device. See the [installation guide](GUIDE.md#installing-tactula-firmware).

**Firmware updates:** See [automatic checks, downloads and touchscreen confirmation](GUIDE.md#automatic-firmware-updates).

**Full feature guide:** [GUIDE.md](GUIDE.md).

**Home Assistant Companion:** [Installation and pairing](docs/COMPANION.md) | [Companion repository](https://github.com/MrSleeps/Tactula-Home-Assistant-Companion-App).

**Screen settings:** [Photo frame](docs/PHOTO_FRAME.md) | [Security](docs/SECURITY.md) | [Firmware variants](FIRMWARE_VARIANTS.md).

**Timer and notifications:** [Countdown timer](docs/COUNTDOWN_TIMER.md) | [Home Assistant notifications](docs/NOTIFICATIONS.md) | [Changelog](CHANGELOG.md).

**Tiles & cards explained:** [Choose and configure every tile type](docs/TILES_AND_CARDS.md), including Weather Clock, climate, sensors, groups, media and Bambu widgets.

**Brand:** tactula uses its own purple-to-blue panel mark, a navy/violet web portal inspired by the media downloader design, and unique `tactula-XXXXXX` Wi-Fi setup and DHCP hostnames. Internal NVS/MQTT compatibility identifiers remain intentionally unchanged.

## Hardware

[Guition JC3248W535](https://aliexpress.com/item/1005007566315926.html): AXS15231B panel over QSPI, AXS15231B touch on I2C. Nothing to wire. 3D printed case: [MakerWorld model 3463113](https://makerworld.com/models/3463113). USB-C cable I use: [AliExpress](https://aliexpress.com/item/1005007148475800.html).

| | |
|:---:|:---:|
| ![TouchDeck in the printed case, front](docs/images/case-front.jpg) | ![Printed case from the back with the USB-C cable](docs/images/case-back.jpg) |

Optional: a single-colour status LED on a free GPIO ([wiring](GUIDE.md#wiring-the-led)), a [vibration motor](GUIDE.md#vibration-motor) for tile taps and a microSD card for wallpapers and brand icons.

The larger [JC8012P4A1C](FIRMWARE_VARIANTS.md) uses a 1280 × 800 display. Read the P4 installation notes before flashing: its touch firmware storage must be preserved.

## Screenshots

Real Tactula device captures. See the [full screenshot gallery](https://tactula.mrsleeps.uk/gallery.html).

| ESP32-P4 (10.1-inch) | ESP32-S3 (3.5-inch) |
|:---:|:---:|
| ![Dashboard on P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/dashbaord-p4.jpg) | ![Dashboard on S3](https://tactula.mrsleeps.uk/assets/images/screenshots/s3/dsahboard-s3.jpg) |
| Dashboard | Dashboard |
| ![Weather on P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/weather-p4.jpg) | ![Weather on S3](https://tactula.mrsleeps.uk/assets/images/screenshots/s3/weather-s3.jpg) |
| Weather | Weather |
| ![Lighting on P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/lights-p4.jpg) | ![Lighting on S3](https://tactula.mrsleeps.uk/assets/images/screenshots/s3/lights-s3.jpg) |
| Lighting | Lighting |
| ![Climate on P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/climate1-p4.jpg) | ![Climate on S3](https://tactula.mrsleeps.uk/assets/images/screenshots/s3/climate1-s3.jpg) |
| Climate | Climate |
| ![Media player on P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/media-p4.jpg) | ![Media player on S3](https://tactula.mrsleeps.uk/assets/images/screenshots/s3/media-s3.jpg) |
| Media player | Media player |
| ![Photo frame on P4](https://tactula.mrsleeps.uk/assets/images/screenshots/p4/photoframe-p4.jpg) | ![Photo frame on S3](https://tactula.mrsleeps.uk/assets/images/screenshots/s3/photoframe-s3.jpg) |
| Photo frame | Photo frame |

## Animations

These animation examples also originate from Keralots' TouchDeck documentation. In Tactula, pick a set under **Display > Animations** (Classic, Calm, Water, Glass, Heavy, or Custom to choose each effect).

| | |
|:---:|:---:|
| ![Calm: ripple on touch, glow when a tile turns on, crossfade between pages, card growing out of its tile](docs/img/anim/calm.webp) | ![Water: drop rings, the on colour flooding out of the finger, a water edge between pages](docs/img/anim/water.webp) |
| Calm | Water |
| ![Glass: highlight under the finger, glossy sheen, pages sliding in depth, card rising like a glass sheet](docs/img/anim/glass.webp) | ![Heavy: the tile bending like water, aurora colours, pages changing column by column](docs/img/anim/heavy.webp) |
| Glass | Heavy |

## What it does

- **Pages of tiles** with hardware-dependent grid limits, sized in half-cell steps, stacked into columns: swipe sideways between columns, up and down within one. [More](GUIDE.md#pages-and-tiles)
- **Home Assistant:** switches, sliders, scenes and scripts, sensors with history charts and warning thresholds, a detail card on long press. Material Design Icons, plus optional [brand icons](GUIDE.md#brand-icons).
- **Home Assistant media controls:** choose a `media_player.*` entity and control playback and volume directly, without a separate PC app.
- **HTTP buttons and sensors** for LAN devices without Home Assistant (Tasmota, Node-RED, your own projects). [Buttons](GUIDE.md#http-buttons), [sensors](GUIDE.md#http-sensors)
- **Conditional tiles and pages:** shown only while a Home Assistant entity is in a chosen state. [More](GUIDE.md#conditional-tiles)
- **Themes:** Ocean, Ember, Amethyst, Forest and Graphite, with optional Glass mode and individual tile colours.
- **Photo frame:** display photographs with an optional clock and weather when idle. [Setup](docs/PHOTO_FRAME.md)
- **Companion:** manage images, crops, remote sources and separate wallpaper/photo frame galleries in Home Assistant. [Setup](docs/COMPANION.md)
- **Countdown timer:** configurable local and Home Assistant alarms with optional Companion sounds. [Setup](docs/COUNTDOWN_TIMER.md)
- **Notifications:** Home Assistant messages in four presentation styles, persistent alerts, custom sounds, recent history and native text-to-speech with custom voices. [Setup](docs/NOTIFICATIONS.md)
- **Security:** optional widget and firmware PINs and web portal authentication. [Setup](docs/SECURITY.md)
- **Screen sleep** on Home Assistant presence, night schedules for the backlight and the status LED. [More](GUIDE.md#screen-sleep)
- **MQTT discovery:** the deck shows up in Home Assistant with its screen, page, night mode and a message toast. [More](GUIDE.md#mqtt-home-assistant-discovery)
- **Edit on the device:** long press an empty spot to move, resize, add or remove tiles. A quick panel from the top edge has brightness, night mode and link status.

## Getting started

1. Download and install a firmware variant from [Tactula Releases](https://github.com/MrSleeps/tactula/releases), following the [installation guide](GUIDE.md#installing-tactula-firmware).
2. Set up WiFi over USB in the same tab, or join the device's **`tactula-XXXX`** network (password `touchdeck1234`, setup page at `http://192.168.4.1`).
3. Open the device IP and follow **Welcome to Tactula** to connect Home Assistant, select your entities and create a starter dashboard. You can also skip setup and configure pages manually.

Updating an existing Tactula device: upload the matching `tactula-v<version>-<family>-<board>-<edition>-ota.bin` asset via **Maintenance > Firmware update**. The `without_bambu` and `with_bambu` variants share the same functionality except the optional Bambu P1S/AMS integration. See [GUIDE.md](GUIDE.md#building-from-source).

## Credits and upstream attribution

**Original project:** [TouchDeck](https://github.com/Keralots/TouchDeck) by **[Rafał Stolarek (Keralots)](https://github.com/Keralots)**. tactula is derived from his code and remains licensed under the original MIT licence; see [LICENSE](LICENSE). Credit for the original design, firmware and groundwork belongs to him. The tactula name, artwork, additional functionality and portal theme are modifications in this fork, not a claim of original authorship of the underlying project.

Built on [LVGL](https://lvgl.io/), [ArduinoJson](https://github.com/bblanchon/ArduinoJson), [arduinoWebSockets](https://github.com/Links2004/arduinoWebSockets), [GFX Library for Arduino](https://github.com/moononournation/Arduino_GFX) (AXS15231B init table) and [Improv WiFi](https://www.improv-wifi.com/) (vendored under `lib/ImprovWiFi`). Fonts: Montserrat (SIL OFL 1.1) with the LVGL symbol set (Font Awesome Free); icons: Material Design Icons, installed on the device by the user.

## License

MIT, see [LICENSE](LICENSE). The vendored Improv WiFi library keeps its own MIT license in `lib/ImprovWiFi/LICENSE`.

## Combined Met Office weather for the touchscreen

Home Assistant's default `weather.met_office_hove` entity contains the condition, temperature, humidity, dew point, pressure, visibility, UV and wind. However, some useful Met Office readings are separate entities: apparent ("feels like") temperature, wind gust and probability of precipitation. The supplied **Template Weather** example combines them into one `weather.*` entity that Tactula can display without provider-specific code.

1. Copy the weather block in [examples/met_office_hove_weather.yaml](examples/met_office_hove_weather.yaml) into your Home Assistant `configuration.yaml` under the existing top-level `template:` list (if you already have `template:`, **do not add a second top-level key**). The file is an example, not a complete replacement configuration.
2. Validate your Home Assistant YAML configuration, then reload Template Entities in **Developer Tools → YAML** (or **Tools → YAML** on newer Home Assistant). If template reload is unavailable, restart Home Assistant using its UI.
3. Confirm that `weather.touchdeck_hove_weather` exists in **Developer Tools → States** and check its attributes. If Home Assistant assigned a suffix because of an existing entity, use the actual entity ID.
4. In the tactula web portal, edit your weather tile, change its Home Assistant entity to `weather.touchdeck_hove_weather`, and save. You can hide the entity ID under **More options → Show entity ID in popup**.

The combined weather entity includes current-condition values and a custom `precipitation_probability` attribute for the popup. It is **not a forecast proxy**; forecast methods on the original Met Office weather entity are not forwarded. Source entities continue to be owned and updated by the Met Office integration. Missing values are left unavailable rather than silently turned into zero. Units are normalized to °C, km/h, km, and hPa.

For a different weather provider, use the same approach with that provider's entity IDs. The touchscreen reads standard weather attributes and the optional `precipitation_probability` attribute; unavailable observations are omitted.

## Optional web portal password

The built-in web portal can use **HTTP Basic Authentication** (disabled by default).
Open **Device → Security**, enter an 8–64-character password, and choose **Enable authentication**.
The username is always `admin`; the browser provides its normal username/password prompt.
The same screen can change the password or disable authentication.

The ESP32 saves only a random 16-byte salt and a PBKDF2-HMAC-SHA256 password
hash (using the bundled Mbed TLS implementation) in NVS, not the plaintext password.
Authentication covers the portal, APIs, live screen image and firmware/file uploads.
The captive-portal connection checks remain available, but they cannot bypass the
password. A full flash/NVS erase via USB will reset a forgotten password. Configuration
exports deliberately do **not** include the auth record.

**Local HTTP only:** Basic Auth does not encrypt credentials over the network.
Use this only on a trusted LAN; do not expose port 80 to the internet. Use a
secure proxy or VPN for remote access.

## Automatic firmware updates

Tactula 2.0 exposes a native Home Assistant update entity through MQTT discovery. Remote installation from Home Assistant requires explicitly enabling the independent installation permission under Maintenance; it is disabled by default. The firmware PIN applies to touchscreen confirmation, not authorised Home Assistant installations. See the [security guide](docs/SECURITY.md).

Tactula supports **automatic update checks and optional automatic downloads**, with **physical touchscreen approval by default for staged updates**.

In the device's web portal, open **Maintenance → Automatic firmware update checks**:

- **Allow beta releases:** disabled by default. Enable this under Maintenance to opt into prerelease testing. The device then checks the separate `https://firmware.mrsleeps.uk/tactula/releases/beta.json` manifest, which provides the latest eligible beta **or newer stable version**. Leaving this off checks stable releases only; switching channels invalidates any pending update offered under the old channel.
- **Check for updates:** enabled by default. The first check runs about **45 seconds after boot**, then **every six hours** after a successful check. Failed checks retry after **30 minutes**. **Check now** requests an immediate check when the updater is idle.
- **Automatically download verified firmware:** disabled by default. When enabled, discovering a newer version downloads it promptly into the *inactive OTA flash partition*. It verifies the expected board/edition, image byte count, SHA-256 checksum and ESP application image before marking it ready.
- **Show an update icon:** controls the normal top-bar update notification. A successfully staged **automatic** download is quiet and shows an icon (when the top bar is enabled), **not a popup**. Tap the icon to open the confirmation.
- **Download OTA** (manual): downloads and verifies the selected update and **automatically displays** the installation confirmation on the touchscreen once staging finishes, whether or not the optional update icon is enabled. Choosing **Not now** closes it without repeated interruptions.
- **Install and restart** for staged touchscreen updates requires physical approval by default. Home Assistant installation is a separate opt-in permission, disabled by default. Neither checking nor downloading installs firmware, changes the boot partition, or reboots on its own. No web-based remote install endpoint is provided.

### Where updates come from

By default the device reads the small stable-only HTTPS manifest at `https://firmware.mrsleeps.uk/tactula/releases/current.json`; devices opted into prereleases use `https://firmware.mrsleeps.uk/tactula/releases/beta.json` instead. Neither queries the large GitHub Releases API. The website's release mirror obtains published assets from [MrSleeps/tactula GitHub Releases](https://github.com/MrSleeps/tactula/releases), verifies their sizes and SHA-256 digests, then atomically exposes the versioned firmware and manifest. Firmware also verifies HTTPS, the exact model and edition, the canonical OTA path, expected size, and the image hash. A temporary check error does not erase a previously verified update.

The download is **not a separate file on the SD card**. It occupies the ESP32's inactive OTA partition. If a newer version is discovered while an earlier one is waiting for installation, the old image is marked unavailable and the newer verified image **overwrites that same partition** when downloaded (if automatic downloading is enabled). No history of older images accumulates. The installed/running partition is not overwritten by this process.

### Manual OTA and troubleshooting

Use **Maintenance → Firmware update** and upload the matching `firmware.bin` (or the release's `*-ota.bin`) for your edition. **Never upload `firmware.factory.bin` or `*-full.bin` into the OTA page**; those are for initial/full USB flashing. Manual OTA is also how to recover from an update-checker bug without publishing a broken release.

If the device cannot see a published update, confirm that `current.json` and the corresponding `/tactula/releases/vX.Y.Z/*-ota.bin` return HTTP 200 on the firmware website, that the **new** version is higher than the firmware currently installed, and that the firmware edition matches. If download links fail despite being present on disk, check the nginx file permissions and rerun the website mirror. Certificate validation remains mandatory; do not use insecure HTTPS workarounds. Background automatic downloads never install themselves.

