# Tactula Companion

Companion is an optional Home Assistant app for managing photographs on one or more Tactula screens. You can still use the dashboard, local wallpaper uploads and Home Assistant controls without it.

## Install

Use Tactula v2.0.0 or later and a current Companion release. You need Home Assistant with Supervisor app support (for example Home Assistant OS), MQTT configured in Home Assistant and on the device, and a supported amd64 or aarch64 Home Assistant host.

[![Add repository to Home Assistant](https://my.home-assistant.io/badges/supervisor_add_addon_repository.svg)](https://my.home-assistant.io/redirect/supervisor_add_addon_repository/?repository_url=https%3A%2F%2Fgithub.com%2FMrSleeps%2FTactula-Home-Assistant-Companion-App)

Alternatively, open Settings > Apps (Add-ons on older installations), open the store, select Repositories from the menu and add:

    https://github.com/MrSleeps/Tactula-Home-Assistant-Companion-App

Install Tactula Companion, start it and open its web UI. Enable Show in sidebar if you want quick access. If the repository is not publicly accessible, install it as a local app instead using the instructions in the [Companion repository](https://github.com/MrSleeps/Tactula-Home-Assistant-Companion-App).

## Pair your screen

Ensure MQTT is connected in both Companion and Tactula before starting pairing. If Companion is disconnected from MQTT, reconnect it before retrying.

1. Enable MQTT on the Tactula device and check that it appears in Home Assistant.
2. Open Devices in Companion and select Pair next to the discovered device.
3. Compare the full 12-digit code shown in Companion and on the touchscreen.
4. If they match, confirm in Companion, then press Accept on the touchscreen. If they differ, decline.
5. Check that the device appears in the registered list and reports Online.

The request expires after two minutes. No separate Home Assistant access token is needed for Companion. Use Edit name to give the screen a friendly name without changing its pairing identity. Firmware version and IP address are updated by authenticated heartbeat responses from compatible firmware.

## Create a gallery

Upload JPEG, PNG or WebP images on Wallpapers, or enable providers on Sources. Use Media to subscribe to folders in Home Assistant's media directory. The original media files are read-only; Companion keeps its own cache.

In Galleries, create a gallery, choose photographs or subscribed sources and select its usage:

- Dashboard wallpaper only
- Photo frame only
- Both (shared gallery)

Assign the gallery to the relevant device or all registered devices and save. A gallery with no assigned device will not be downloaded. On your Tactula web portal, open Wallpapers and select Tactula Companion as the source. Save the settings and allow synchronisation to finish. You can request a manual sync from the same page.

A device can belong to several galleries. Identical images in several assigned galleries share a cached JPEG. Independent dashboard and photo frame galleries require a microSD card; internal flash uses the firmware's existing limits and sync schedule.

## Crops and updates

Use Adjust crop in the Companion wallpaper library to reposition and zoom an image. Shared landscape and portrait crops work across display sizes; choose a registered device to override its crop. Originals are preserved.

On microSD, gallery changes, additions, removals and crop revisions automatically trigger synchronisation. Valid cached photographs remain available if Companion is offline. The portal labels cached images Wallpaper, Photo frame or Both. See [Photo frame](PHOTO_FRAME.md) for idle display settings.

## Alarm sounds and connection status

With Tactula 2.0 and Companion v0.8.6 or later, upload WAV or MP3 sounds under Sounds in Companion. Enable the existing authenticated wallpaper delivery option, then select a sound under Time on a paired device. The catalogue supplies measured duration for remote countdown alarm repeats. Sounds are stored in Home Assistant Media; playback is performed by your chosen Home Assistant media player, not the Companion app. The All connections panel reports authenticated Companion connectivity independently of the selected wallpaper source. See [Countdown timer](COUNTDOWN_TIMER.md) and [Notifications](NOTIFICATIONS.md).

## Network and storage

Allow your devices to reach Home Assistant on TCP 9274 for image delivery. MQTT handles discovery, pairing and notifications. The delivery requests and responses are authenticated, but ordinary HTTP does not encrypt the photographs. Keep the API on your trusted LAN; do not forward it to the Internet. The optional legacy TLS listener on 9275 is not required.

Configure library and remote cache quotas in Home Assistant's app Configuration page. A library limit of zero preserves the existing quota or defaults to 2048 MiB for a new install. Back up Companion's persistent data to preserve images, pairing, galleries and crops.

## Troubleshooting

- Device missing: check Home Assistant discovery, MQTT and compatible firmware.
- Pairing fails: compare the code, confirm on both sides and check MQTT.
- No photographs: check gallery membership, device assignment, the selected wallpaper source and port 9274.
- Wrong photographs in photo frame: check the usage labels and microSD storage.
- Old firmware version or IP: update both components and allow the next heartbeat.
- Source imports fail: check provider cooldowns, file limits and storage quotas.

Companion is still being tested on the S3; most hardware testing so far has been on the P4. See the [Companion repository](https://github.com/MrSleeps/Tactula-Home-Assistant-Companion-App) for its own documentation and issue tracker.
