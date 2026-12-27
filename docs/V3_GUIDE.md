# Getting started with Tactula V3

> This guide covers Tactula 3.0.0 through 3.3.0 and newer compatible v3 releases. If you still run v2, use the [v2 guide](https://github.com/MrSleeps/tactula/blob/v2.0.0/GUIDE.md). Back up your configuration and SD card before upgrading.

Tactula is a local touchscreen dashboard for Home Assistant. You can use it to control lights, switches and scenes, keep an eye on sensors, show photos or build a dashboard for a particular room. The optional Companion app manages several screens from Home Assistant.

V3 changes how extra features are installed. Bambu, climate, media and other specialist widgets are supplied by extensions rather than being bundled into separate firmware editions. Install what you need on each screen.

## 1. Choose your screen

| Board | Display |
| --- | --- |
| Guition JC3248W535 (ESP32-S3) | 3.5-inch, 320 x 480 |
| Guition JC8012P4A1C (ESP32-P4) | 10.1-inch, 1280 x 800 |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-7B | 7-inch, 1024 x 600 |

A microSD card is recommended for photos, wallpapers and extensions. A larger P4 screen has more room and memory for demanding widgets, but not every extension works on every board. Check the extension's compatibility before installing it.

## 2. Install or upgrade

Use the [Tactula firmware installer](https://firmware.mrsleeps.uk/tactula/) or download the matching firmware from [GitHub Releases](https://github.com/MrSleeps/tactula/releases). Select the stable channel and the exact hardware model. If the stable installer still offers v2 for your board, wait for its verified v3 release rather than selecting a different board.

- New device: use the board-specific USB installation instructions. The S3 and the two P4 boards are not interchangeable.
- Existing device: open its web portal and go to **Maintenance > Firmware update**. Use only the matching OTA image or the built-in update checker. Never upload a full USB image through OTA.
- Guition P4: do not erase flash or overwrite the factory touch firmware in NVS. Read the [P4 installation warning](../FIRMWARE_VARIANTS.md#firmware-downloads-and-installation) before using USB.

### Which firmware file?

Each new board-only V3 release uses the same version in its filenames. Choose the correct hardware suffix:

| Board | Filename suffix before `-full.bin` or `-ota.bin` |
| --- | --- |
| Guition S3 | `s3-jc3248w535` |
| Guition 10.1-inch P4 | `p4-jc8012p4a1c` |
| Waveshare 7B | `p4-waveshare_7b` |

There is one firmware per board. Add extra features through extensions. Earlier beta releases used edition suffixes; existing devices can still update via the compatibility paths on the firmware mirror. Use the full image for board-specific USB installation and the OTA image for a supported web update. Check `SHA256SUMS.txt` in the release if downloading manually. Do not use the Guition P4 USB procedure on the Waveshare.

### Moving from V2 or an earlier v3 beta

Before updating, open **Maintenance > Configuration backup > Export configuration** and keep the file somewhere safe. Back up your microSD card separately. Wi-Fi credentials, the Home Assistant token, passwords and printer access codes aren't included in the configuration export. Keep a secure record of anything you would need to set up again.

On the first boot, a dedicated migration screen appears only if storage changes are needed. Let it finish; power must remain connected. The firmware moves the legacy `/touchdeck` SD root to `/tactula`, custom icons to `icons/custom` and weather assets to `icons/weather`, verifies the layout and resumes startup without requiring an extra restart. Wi-Fi, existing settings and dashboard data are preserved. If the migration reports a conflict, back up the card and consult [SD storage migration](SD_STORAGE_MIGRATION.md); do not format it.

Don't assume that all old widgets will work without their extensions. After updating, install and start the compatible extensions for your existing layout, then check each page and re-enter module-specific settings if needed. Replace any older widgets that cannot be converted. Avoid formatting storage or factory resetting the screen just to fix a missing widget.

If the updater doesn't offer a compatible V3 image, don't force an update by renaming a different board's firmware. Use the release-specific migration instructions when available.

## 3. Connect to Home Assistant

1. Connect the screen to Wi-Fi using the installer or the setup hotspot shown on the screen. The setup portal is at `http://192.168.4.1` when connected to the hotspot.
2. Once connected, open the device's IP address in your browser.
3. Follow **Welcome to Tactula**, or open **Home Assistant** in the portal.
4. Enter your local Home Assistant URL and a long-lived access token (create one at the bottom of your Home Assistant user profile).
5. Check the connection, refresh the entity list and create a starter dashboard, or skip the wizard to make your own.

Most controls talk directly to Home Assistant over your local network. MQTT is optional for basic dashboards, but you'll need it for discovery, Companion pairing and some automation features.

To enable MQTT, open the Home Assistant settings in Tactula, enter your broker details and enable discovery. Check that the device appears under Home Assistant's MQTT integration.

Set a portal password under **Device > Security** if others use your network. Keep the portal and MQTT broker off the public internet. See [security](SECURITY.md) for passwords and PINs.

## 4. Install extensions

Open **Extensions > Discover** in the device's web portal.

1. Click **Check catalogue** to refresh the list.
2. Find the extension you want, check its hardware/firmware compatibility and click **Install**.
3. Open **Installed**, check that it's running and use **Start** if necessary. Enable autostart if you want it to run after a reboot.
4. Open the extension's own settings page, if it has one, and configure it.
5. Open **Pages & tiles** to add its widgets.

Examples of extensions in the [official catalogue](https://github.com/MrSleeps/tactula-Extensions):

| Extension | What it adds |
| --- | --- |
| Climate | Thermostat widgets and controls for Home Assistant climate entities |
| Media Player | Playback, volume and media player selection |
| Weather Plus | Current conditions, hourly and daily forecasts |
| Bambu | Printer status, temperatures, print progress and AMS widgets |
| Clock Studio | Additional clock designs |
| News | News widgets |
| Calendar | Calendar agenda widgets for Home Assistant calendar entities |
| Music Assistant | Music Assistant player, presets, library search and queue controls |
| Cameras (requires 3.1.0+) | Home Assistant camera snapshots, expanded views and automatic camera cycles |
| Advanced Timers (requires 3.2.0+) | Six local countdowns, global timer controls, custom sounds, MQTT and optional HA timer widgets |
| Voice Assist | Home Assistant voice control on supported microphone-equipped hardware |
| [Assist Display](ASSIST_DISPLAY.md) (3.3+, P4) | Animated external Assist satellite feedback and optional captions |

With compatible 3.3 modules, [shared room/global timers](EXTENSIONS.md#shared-room-and-global-timers) use the optional HA integration and [Announcement audio](NOTIFICATIONS.md) supports compatible Sonos/media players. Catalogue availability and hardware validation apply.

The catalogue is the source of truth for released extensions. If an extension isn't listed or is marked incompatible, it may not be available for your board yet. Extension capacity and availability depend on your board; available memory may limit how many you can run together, particularly on the S3.

See [Extension setup](EXTENSIONS.md) for individual widget instructions.

Use **Discover** to check for an **Update**. The catalogue is signed and does not expire. The screen checks for changes after startup and roughly every six hours when connected; failed checks are retried. A manual check is useful when a new extension has just been released. It does not reinstall your extensions. If a check fails, previously verified catalogue data can still be used; revoked releases are blocked once the screen receives the updated signed catalogue. **Installed** lets you stop or remove extensions and, where available, roll back to a previous verified version. Before removing an extension, check which pages use it. Its widgets will not work while it is stopped or missing. Remove or replace any obsolete tiles. Rollback depends on a locally retained previous version and current catalogue verification; revoked builds cannot be restored.

If the Extensions page reports recovery mode after an interrupted startup or a very quick reboot, review the installed extensions, disable suspect autostart entries, clear recovery mode and reboot. Let the last extension start and allow at least 60 seconds before another deliberate restart. Do not repeatedly retry an extension that causes a crash. See [crash diagnostics](CRASH_DIAGNOSTICS.md).

The **Developer** tab is for manually installing compatible ELF builds. Most users won't need it. Native extensions run with firmware privileges, so only install code from a source you trust. A signed catalogue install is preferable.

## 5. Make the dashboard yours

Open **Pages & tiles** to use the redesigned Dashboard editor. Select a page from the visual thumbnails, use the searchable Widget library to add a tile, and drag or resize it on the canvas. Select a widget to edit its entity, label, icon, colours and other options in Properties; select Page for grid, name and visibility settings. Choose Landscape or Portrait in the preview and use **Save to device** when finished. Extension widgets appear when their extension is running. From v3.1, compatible widgets can also show an ordered entity list in Properties instead of a single entity picker. For example, Camera cycle lets you add, remove and reorder the cameras separately for each widget. Save the page to store those choices. The device renderer may look different from the structural editor preview.

From Tactula 3.2.0, ESP32-S3 devices support up to **16 pages** and ESP32-P4 devices up to **32 pages** (including linked pages and any printer starter pages). The editor reads the limit from the device. Larger dashboards allocate animation and Glass backgrounds on demand, so a swipe to an uncached page may jump directly rather than animate. Widget complexity, artwork and running extensions still affect available memory. Existing layouts do not need migration. Back up the dashboard before downgrading: older firmware cannot load a layout above its own page limit, but does not erase it.

- Swipe left/right between page columns and up/down within a column.
- Long press a control to open its detail card, where supported.
- Long press an empty part of the screen to edit the current page.
- Pull down from the top for brightness, night mode, screen off and quick settings.
- Set **Return after (minutes)** and **Return to page** in the display settings if you want the screen to return to a chosen page after inactivity. Set the time to zero to disable it; leaving the target blank uses the first page.

For more options see [photo frame](PHOTO_FRAME.md), [timers](COUNTDOWN_TIMER.md), [notifications](NOTIFICATIONS.md) and [tile groups](TILE_GROUPS.md). Older tile screenshots and instructions may show the V2 portal.

## 6. Use Companion (optional)

[Install Tactula Companion](https://github.com/MrSleeps/Tactula-Home-Assistant-Companion-App) from the Home Assistant app store repository. It is an app (formerly add-on), not a HACS integration. It requires Home Assistant with app support and a working MQTT broker.

Open Companion's **Devices** page, select **Pair** next to your screen and compare the full verification code on both displays. Confirm in Companion and accept on the touchscreen only if the codes match.

Companion can manage shared wallpapers, photo frame galleries, device-specific crops and sounds. To send photos to a screen, create a gallery, assign it to the device, then choose **Tactula Companion** as the wallpaper source in the screen's portal. Independent wallpaper and photo frame galleries need microSD storage.

To copy a dashboard, use **Devices > Copy layout** in Companion. Both devices must be online and paired. Install any required extensions on the destination first; the copy replaces its pages and tiles but preserves device-specific settings, wallpapers and pairing. A layout must fit the destination's supported grid and page limit. For example, reduce a 32-page P4 layout to 16 pages before copying to an updated S3, or to eight pages before copying to older firmware. Read the [Companion instructions](https://github.com/MrSleeps/Tactula-Home-Assistant-Companion-App#copying-a-dashboard-to-another-device) before copying between versions.

## 7. Voice Assist (Waveshare 7B)

Voice Assist is an optional extension, not a requirement for Tactula. The current implementation targets the Waveshare 7B's built-in microphone and speaker.

1. Set up a working Assist pipeline in Home Assistant with speech-to-text, a conversation agent and text-to-speech.
2. Install and start the matching Voice Assist extension.
3. Open its **Voice** page and select your Assist pipeline. Test the microphone and speaker before enabling hands-free listening.
4. For local wake-word detection, upload a compatible microWakeWord v2 model, configure its settings and enable listening. Stop listening before replacing the model.
5. Save your settings and enable extension autostart if you want voice control after a restart.

If the television keeps triggering the wake word, increase the detection threshold a little at a time. Higher values are less sensitive; 100% effectively disables wake-word detection. Single Command mode listens for one request; Continuous mode can keep the conversation going.

Assign your Tactula MQTT device to the correct Home Assistant area for room-aware commands such as "turn on the lights".

Compatible firmware exposes microphone, internal speaker and continuous conversation switches in Home Assistant. Turning off the microphone stops capture; it is a software mute, not a physical disconnect. Turning off the internal speaker delegates spoken replies to an MQTT event for a Home Assistant automation, rather than automatically selecting an external speaker. See [Voice Assist](VOICE_ASSIST.md) for an example, microphone tuning and volume controls.

## 8. Monitor your screens

The **Overview** page in the web portal shows device diagnostics. With MQTT discovery enabled, v3 also exposes diagnostic sensors on each Tactula device in Home Assistant. You can add these to a dashboard to compare screens and view their history.

- Internal RAM and PSRAM: current free memory, minimum free memory and largest contiguous free block (all in bytes).
- Memory allocation failures, MQTT worker and main loop stack headroom.
- Uptime (seconds) and last reset reason.

The MQTT diagnostics are published roughly once a minute and on connection. Minimum free memory and stack headroom are low-water marks: they retain the lowest recorded value during the monitoring window, even after memory is released. They reset on reboot. Allocation failures are counted for the current boot.

**Waveshare 7B:** Earlier V3 builds could report a minimum free PSRAM of zero despite having plenty of free memory. In v3, the firmware attempts to restart ESP-IDF's native minimum heap monitor during application setup if it detects this condition. When successful, both internal RAM and PSRAM minima are measured from that point, not from the earlier SDK startup. These are native low-water marks, not periodic samples. The existing MQTT entity IDs are unchanged. A low minimum on its own does not mean the screen is currently low on memory; check the current free memory and largest block as well.

If you are investigating unexpected restarts, check uptime, last reset reason and allocation failures together. A panic indicates an abnormal reset, but the cause needs the crash log or backtrace. The Debug page retains the last recorded crash across updates and restarts; compare its ELF fingerprint with the exact build before treating it as a new incident.

## Something not working?

| Problem | Try this |
| --- | --- |
| Can't open the portal | Check the screen's IP and that your computer is on the same network. |
| Home Assistant entities missing | Check the URL and token, then refresh the entity list. |
| Extension won't install | Refresh the catalogue, check firmware/board compatibility and free storage. |
| Widget says unavailable | Check the extension is installed, running and configured. |
| Companion cannot see the screen | Check MQTT discovery, broker credentials and network access. |
| Dashboard copy fails | Check both devices are online, required extensions are running, the layout fits and the SD card is mounted. |
| Weather has no forecast | Choose a Home Assistant weather entity that provides the requested forecast type. |
| Voice doesn't respond | Test the Assist pipeline in Home Assistant, check the microphone switch, extension status and wake-word settings. |

For bugs, report your board, firmware and extension versions, what you were doing and any relevant logs. Remove tokens, passwords and printer access codes before posting. [Open an issue](https://github.com/MrSleeps/tactula/issues).
