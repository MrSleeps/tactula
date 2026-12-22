# Tactula V3 extensions

Extensions add specialist widgets and settings without installing a different firmware edition. Open the device's web portal and go to **Extensions > Discover**. Install the version offered for your board, then check **Installed** to make sure it is running. Enable autostart if you want it to start after reboot.

The catalogue controls which versions are available. Not all of the extensions below will necessarily be available on every board. Capacity depends on your hardware; on smaller screens keep an eye on memory if you run several demanding widgets. See the [public catalogue](https://github.com/MrSleeps/tactula-Extensions).

## Climate

Add a climate widget in **Pages & tiles**, select a Home Assistant `climate.` entity and save. The widget uses the temperatures, modes and controls supported by that entity. Open its detail view for additional controls. If the target temperature or mode is unavailable, check the entity in Home Assistant before changing the Tactula configuration.

## Media Player

Open the Media section and choose the default player if you want several widgets to share one entity. In **Pages & tiles**, add a Media Player widget and either select a specific `media_player.` entity or leave it unset to use the default. If neither is configured, choose a player before using the widget.

The controls and playback information depend on what Home Assistant receives from the player. For example, some televisions report the foreground app but not whether a programme is playing. A play/pause toggle is useful in that case; don't expect an accurate progress bar from an entity that does not expose playback position.

## Weather Plus

Add a current conditions, hourly forecast or daily forecast widget. Select your Home Assistant `weather.` entity and configure the colours and layout. The current conditions widget can open a detailed forecast when configured to do so. A provider must actually support hourly or daily forecasts for those widgets to show data. If a forecast is missing, check the provider in Home Assistant and save the widget configuration again.

Animated icons can be more demanding on the S3. Prefer static icons when the option is available if animations affect responsiveness.

## Bambu

Install Bambu, then open its printer settings and enter the connection details requested by the portal. Use the printer's local address, serial number and access code where applicable. Add printer status, temperature, progress or AMS widgets to a page. Some printer models do not expose all of those values. Do not share your access code in a screenshot or bug report.

If the printer cannot be reached, check network access and the printer's local connection settings first.

## Clock Studio

Install Clock Studio and add one of its clock widgets to a page. Choose the available face and appearance options. Set the device's timezone correctly in its normal settings; changing a clock face does not change the system time.

## News

Add a News widget and select the Home Assistant sensor providing the news feed. Check that the sensor has the expected headline data and attributes. Start with a small feed if you are testing on the S3. If updates stop or Home Assistant repeatedly disconnects, temporarily stop the extension and report the sensor format, board and firmware/extension versions (without private information).

## Voice Assist

Voice Assist is for supported microphone-equipped hardware, currently the Waveshare 7B. It needs a working Home Assistant Assist pipeline. See the [Voice Assist guide](VOICE_ASSIST.md) for wake words, microphone settings, speaker routing and MQTT announcements.

## Calendar

Install Calendar and add an agenda widget in **Pages & tiles**. Select Home Assistant calendar entities and configure the display options offered by the widget. Event data comes from Home Assistant; check permissions and that your calendars actually contain upcoming events. [Calendar user guide](https://github.com/MrSleeps/tactula-Extensions/blob/main/source/calendar-v1.0.0/modules/calendar/USER_GUIDE.md).

## Music Assistant

Install Music Assistant and choose a compatible default player. Add its widgets to the dashboard. Use player, presets, queue and library search controls as supported by the active Music Assistant connection; playback and artwork availability depend on the configured providers and player. [Music Assistant user guide](https://github.com/MrSleeps/tactula-Extensions/blob/main/source/music-assistant-v1.0.0/modules/music-assistant/USER_GUIDE.md).

## Cameras

**Requires Tactula 3.1.0 or newer.** Install Cameras from Extensions > Discover when it is available for your board and make sure it is running. Your cameras must already be integrated with Home Assistant as `camera.*` entities. No separate Frigate connection or camera credentials are needed.

- **Camera:** In **Pages & tiles**, add a Camera widget and choose one camera in Properties. Snapshots refresh while the widget is visible; tap it to open a larger view.
- **Camera cycle:** Add the Camera cycle widget. In its Properties, use **Add camera** to choose up to eight cameras, use the arrows to change their order and remove entries you do not want. Choose a 5, 10, 15, 30 or 60 second interval (default 10 seconds). Save the page to the device. Each widget has its own list and interval, so you can have different cycles on different pages.
- Tap a cycle widget to advance immediately. It tries to preload the next picture one second before switching. A slow request may keep the current picture visible for up to two extra seconds, then show the usual loading state. Failed cameras are skipped.

Pictures preserve a 16:9 aspect ratio; wider or taller sources may be centre-cropped. Cameras uses refreshed JPEG snapshots rather than live video, and compatible Frigate cameras work just like other Home Assistant cameras. Frigate recording history, detections and controls are not included. If snapshots are unavailable, check that Home Assistant can show the camera image and that the Tactula Home Assistant connection is working.

If you tested the earlier development build with a shared camera list, reselect the cameras in each cycle widget. Normal Camera selections are unchanged. The signed catalogue indicates availability for your board and firmware.

## Advanced Timers

When Advanced Timers is available in the catalogue, install it and add **Advanced Timers** (a large tile) and **Next Timer** (a compact summary) in Pages & tiles. The extension supports six independent local countdowns, configurable names and preset durations, custom durations, pause/resume, restart, cancel and add one minute. Local timers continue when you switch pages and do not need Home Assistant. They are cleared on reboot or extension stop. The manager displays occupied timer cards and centres creation controls when no timers exist.

Configure completion alerts and optional one-shot audio under **Notifications**. For a shared timer, add the optional **Home Assistant Timer** widget and select an existing `timer.*` helper. HA manages its state and completion automations. In the web portal under **Personalise & connect > Advanced Timers**, the optional **Select Home Assistant timer** field sets a default for HA timer widgets. Local widgets do not require selecting an entity. For development builds in Firmware Builder, select the module ID `advanced-timers`.

The original [clock-tile countdown](COUNTDOWN_TIMER.md) and its repeating alarm settings remain unchanged.

## Updates, removal and recovery

The signed catalogue does not expire. Tactula checks for updates and revocations in the background; use the manual catalogue check if you want to see a newly published release immediately. A check is not an automatic extension upgrade. Open Discover and choose Update for the extension you want to upgrade.

If an extension causes problems, stop it in Installed and disable autostart if needed. Use Rollback when a verified previous version is available. A revoked version cannot be installed or restored. Uninstall removes the extension, not the rest of your dashboard; check any pages using its widgets afterwards.

If recovery mode suppresses autostart, review modules and disable any suspected module before clearing recovery and rebooting. After the last module starts, allow at least 60 seconds before restarting again; an early restart can leave the startup guard armed. Historical crash reports may remain in Debug after recovery.

The Developer tab is intended for testing manually built ELF files. Use the official catalogue for normal installations. Native extensions execute as firmware code; do not install binaries from untrusted sources.

[Back to the V3 guide](V3_GUIDE.md)



