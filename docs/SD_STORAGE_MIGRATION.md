# Tactula v3 SD storage migration

Tactula uses `/tactula` as its SD data root. This is a storage layout change,
not a reset of the device or its network configuration.

| Data | New location |
| --- | --- |
| Custom PNG artwork | `/tactula/icons/custom/` |
| Weather packs | `/tactula/icons/weather/` |
| Brand fonts and metadata | `/tactula/icons/` |
| Wallpaper and companion photo galleries | `/tactula/wall/` |
| Uploaded sounds | `/tactula/sound/` |
| Cached voice prompts | `/tactula/voice/` |
| Wake word model | `/tactula/wake-model.tflite` |
| SD entity catalogue | `/tactula/ha_entities.json` |

Other existing files under the legacy SD root follow it when the directory
is renamed. LittleFS paths and the installed extension storage format are
unchanged. Browser and companion API routes are unchanged.

## First boot

Back up your SD card before upgrading. On boot, if the old directory exists
and the new one does not, Tactula renames the directory in place. It does not
copy each wallpaper or format the card. It then renames the custom icon
folder and migrates remaining weather pack artwork. An existing card that
needs work displays a dedicated migration screen before the dashboard is
loaded. It reports directory and weather asset progress, then verifies the
layout. A new or already migrated card follows normal startup.

Successful migration continues booting without restarting. On failure,
Tactula shows a warning, retains available data, and continues with its
compatible paths; the reason is available in the Storage page. It does
not retry failed operations in the same boot or automatically restart.
After a panic/watchdog reset during migration it defers the interrupted
migration until a deliberate restart or power cycle, to avoid a repeat
crash loop. See [boot migration manager](BOOT_MIGRATIONS.md).

An earlier v3 beta may have created `/tactula/icons/weather` alongside the
legacy root. Tactula recognises that exact layout and consolidates it without
overwriting any contents. If both roots have real data or a rename fails,
Tactula retains the legacy root and reports the issue in Storage and the
serial log. A conflicting custom icon directory is likewise retained.
No conflicting files are deleted. To resolve a conflict, power off and
back up the card, reconcile both trees manually, and restart. Never format
the card to resolve a naming conflict.

## Settings and network compatibility

The existing NVS namespace (`touchdeck`), Wi-Fi credential keys, static
network settings, Home Assistant credentials, auth namespaces, and the
LittleFS portable-settings overlay remain unchanged. These identifiers are
on-device persistence contracts, not product branding. Duplicating the
namespace on constrained NVS partitions could prevent settings from being
saved. Existing setup AP credentials also remain unchanged.

New configuration backup exports use the `tactula-config` format identifier.
Both `tactula-config` and the original `touchdeck-config` identifier are
accepted on import. The schema is unchanged; neither format imports or
exports Wi-Fi credentials.

## Downgrading or moving cards

Older firmware expects the old SD directory and custom icon folder names.
Back up the card before a downgrade; with the device powered off, rename
`/tactula` to `/touchdeck` and `icons/custom` to `icons/bedroom` if the destinations
do not exist. Older weather firmware may also expect its weather artwork in
the old custom folder; reinstall weather packs on that version if necessary.
Never replace an existing directory without inspecting its contents.
Wi-Fi and other NVS settings do not require renaming.

## Upgrade acceptance checks

- Upgrade an already configured device; do not factory reset.
- Verify the same hostname, Wi-Fi connection, static/DHCP settings, portal
  authentication, Home Assistant connection and brightness.
- Check the custom gallery, MDI/brand icons, weather clock and photo frame,
  wallpapers, sound playback, cached voice prompts and wake model as applicable.
- Confirm existing pages and extensions still load.
- Save a non-network setting, restart again and verify it persisted.
- Export a new configuration backup and import a previous compatible backup.
- Check Storage for the active SD root and any migration warning.

Run these checks on each supported ESP32 variant before promoting the build.
