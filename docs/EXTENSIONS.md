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

## Assist Display

For Tactula 3.3+ on ESP32-P4, Assist Display mirrors an external Home Assistant Assist satellite without microphone or audio playback. Direct web pairing, configurable phase colours, optional captions and photo frame overlays are supported. See the [Assist Display setup guide](ASSIST_DISPLAY.md). This module is P4-only initially; check the signed catalogue for availability.

## Advanced Timers

**Advanced Timers 1.0.0 requires Tactula 3.2.0 or newer.** Shared timers and repeating completion sounds require Tactula 3.3 and the matching updated module. It supports the Guition ESP32-S3, Guition ESP32-P4 and Waveshare 7B. Install and start it from **Extensions > Discover**; enable autostart if desired.

### Set up your timers

In **Pages & tiles**, add:

- **Advanced Timers** (4 × 4): the local timer manager. Give it a large tile, particularly on S3.
- **Next Timer** (2 × 1): a read-only summary of the soonest running countdown and timer counts.
- **Home Assistant Timer** (2 × 2 or larger): optional controls for an existing Home Assistant `timer.*` helper; choose its entity in Properties.

Open **Personalise & connect > Advanced Timers** in the web portal to configure preset names and durations (defaults: 1, 5, 10 and 30 minutes). The optional **Select Home Assistant timer** field sets a default for HA timer widgets only. Local widgets need no Home Assistant entity.

Tap a preset or select **Custom** to choose hours, minutes and seconds and enter a name using the touchscreen keyboard. Durations range from one second to 23:59:59. Up to six local timers can occupy slots, including completed timers awaiting clearance. Pause/resume, add one minute, restart at the original duration or cancel/clear a slot. Timers keep running while you switch pages or the screen is off, without needing Wi-Fi or Home Assistant; rebooting or stopping/uninstalling the extension clears local timers. Preset settings survive.

### Global timer controls

**Show active timers in top bar** is enabled by default. With the dashboard header visible, a stopwatch indicator shows the soonest running timer and the number of additional running or paused timers (a pause marker if all are paused). Tap it from any dashboard page to open the full timer manager, even without a timer widget. The indicator hides when no timers remain running or paused. Dashboard lock, other system screens and night screen-off settings still apply.

### Completion sound and output

Local timers send a persistent notification at completion. Configure wake behaviour, visual alerts and night settings under **Notifications**. Choose a custom completion sound in **Advanced Timers** or leave it blank to inherit the notification sound. Upload a WAV from **Audio**, choose a paired Companion sound or use a Home Assistant media URI or HTTP(S) audio URL.

- **Timer sound output:** inherit Notifications, Tactula speaker, Home Assistant player, Both, or Silent (visual only).
- The local speaker option is available on S3 and Waveshare 7B, not Guition P4. Home Assistant and Companion media URLs are remote-only; a local WAV is needed for local playback.
- For remote playback select a Home Assistant media player or leave the selection blank to inherit the Audio default player. For Both, use an uploaded WAV that can also be served to Home Assistant.
- In compatible 3.3 builds, **Repeat sound until dismissed** defaults to on. Disable it for a one-shot chime. Measured sound duration takes priority over **Sound length if unknown (seconds)** (default 10; set 0 for one-shot when duration is unknown). An already-playing clip can finish after dismissal.
- Under **Audio > Home Assistant audio**, select **Announcement** for compatible remote players such as native Sonos, or leave the default **Normal playback**. Announcement requests ducking/resumption from the player.
- Global Audio, Silent output and Notifications quiet-at-night settings still apply. Dismiss the notification separately from clearing the timer.

Home Assistant Timer widgets remain independent: HA owns their state, and `timer.finished` automations can provide their completion alerts. The extension does not infer HA completion from idle state. Local-scope timers remain independent; room and global scopes use the optional Home Assistant integration. The original [clock-tile countdown](COUNTDOWN_TIMER.md) and its repeating alarm settings are unchanged. Do not rely on timers for safety-critical reminders.

### Shared room and global timers

Requires Tactula 3.3, the matching Advanced Timers module, Home Assistant Core 2026.12.2 or later, the [Tactula integration v0.2.0](https://github.com/MrSleeps/tactula-home-assistant-integration) and the existing MQTT broker. No Companion required.

1. Assign each Tactula and external voice satellite to its Home Assistant area. If multiple displays are in one area, mark exactly one **Primary display for Home Assistant room** in Advanced Timers.
2. Enable **Allow MQTT timer control** and **Display shared room and global timers** on participating displays.
3. Set **Default timer scope** (local, room or global). Presets and native Assist starts use the default; override in the custom timer editor or with the integration's `tactula.start_timer` action.
4. To route external Assist voice starts, open the Tactula integration's Configure options in Home Assistant and select the satellite. If it has an enabled native timer list (e.g. techo5 Echo Dot), clear its active timers and disable only that native timer-list entity, not its satellite or device. Confirm the Room timers alias is available.

Local timers remain on their owner, room timers mirror within the area, and global timers mirror on participating displays. Only the owner plays its completion sound. Mirrors forward controls through the integration, expire on disconnect, and never issue alerts. Native Assist does not add a special global-timer phrase; use the owner's default scope or explicit scope via UI/action. S3 and multi-display acceptance still need verification.

### Control local timers with MQTT

Enable MQTT, keep Advanced Timers running and enable **Allow MQTT timer control**. The device uses a six-character lowercase hexadecimal transport ID, not its friendly name. Listen to `tactula/+/status` in Home Assistant's MQTT integration and read the middle segment of the topic, or find the `tactula_a1b2c3` MQTT device identifier and remove the prefix.

In Home Assistant **Developer tools > Actions**, switch to YAML mode and run the following example to start a ten-minute Pasta timer. Replace `a1b2c3` with your device ID. Duration is in **seconds**.

```yaml
action: mqtt.publish
data:
  topic: "tactula/a1b2c3/extensions/advanced-timers/set"
  retain: false
  payload: >-
    {{ {"action":"start","text":"Pasta","number":600,
        "sent_at":as_timestamp(now()) | int} | to_json }}
```

To extend the same timer by one minute:

```yaml
action: mqtt.publish
data:
  topic: "tactula/a1b2c3/extensions/advanced-timers/set"
  retain: false
  payload: >-
    {{ {"action":"add_minute","text":"Pasta",
        "sent_at":as_timestamp(now()) | int} | to_json }}
```

| Action | Fields besides action and sent_at |
| --- | --- |
| start | number (1–86399 seconds), optional text (name) |
| pause | text (exact timer name) |
| resume | text (exact timer name) |
| add_minute | text (exact timer name) |
| restart | text (exact timer name) |
| cancel | text (exact timer name) |

Use unique, case-sensitive names (up to 48 UTF-8 bytes). A named start never overwrites an existing timer. Each command must be non-retained with a fresh Unix timestamp in seconds. The device's clock must be synchronised; timestamps 15 seconds old or more than five seconds ahead are rejected. The prefix is always `tactula/` regardless of the HA discovery prefix. Legacy name-based MQTT commands have no acknowledgement; the compatible integration uses separate live non-retained state and scoped acknowledged commands. Verify the result on the device.

### Troubleshooting

If Advanced Timers does not appear, refresh the catalogue and check the firmware version. If S3 reports `Unmapped relative relocation` / `ret=-22`, upgrade to Tactula 3.2.0 or newer, which contains the loader fix. For audio problems check master Audio, Notifications night settings, selected sound and the remote player. For MQTT, check the transport ID, exact timer name, module status, MQTT connection and timestamp.

Read the [current Advanced Timers user guide](https://github.com/MrSleeps/tactula-Modules/blob/main/modules/advanced-timers/USER_GUIDE.md) for more examples and troubleshooting.

## Updates, removal and recovery

The signed catalogue does not expire. Tactula checks for updates and revocations in the background; use the manual catalogue check if you want to see a newly published release immediately. A check is not an automatic extension upgrade. Open Discover and choose Update for the extension you want to upgrade.

If an extension causes problems, stop it in Installed and disable autostart if needed. Use Rollback when a verified previous version is available. A revoked version cannot be installed or restored. Uninstall removes the extension, not the rest of your dashboard; check any pages using its widgets afterwards.

If recovery mode suppresses autostart, review modules and disable any suspected module before clearing recovery and rebooting. After the last module starts, allow at least 60 seconds before restarting again; an early restart can leave the startup guard armed. Historical crash reports may remain in Debug after recovery.

The Developer tab is intended for testing manually built ELF files. Use the official catalogue for normal installations. Native extensions execute as firmware code; do not install binaries from untrusted sources.

[Back to the V3 guide](V3_GUIDE.md)



