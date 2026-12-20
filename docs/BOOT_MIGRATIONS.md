# Boot migration manager

The shared boot migration phase handles potentially long, versioned data
migrations before dashboard resources, networking and extensions start.
It uses a dedicated LVGL screen on all supported devices; if the panel
cannot initialise, it still runs with serial diagnostics and no display
observer. A blank/already migrated card does not enter the migration screen.

## Startup ordering

1. Load existing settings using the compatibility loader. Rotation,
   brightness and SD enable are ordinary settings reads, not migrations.
   If a legacy settings schema must be converted to read these values,
   that small compatibility operation has to happen before the panel.
2. Mount the SD card (S3 preserves its pre-panel mount order; P4 preserves
   its post-panel mount order).
3. Once LVGL is ready, run pending data migrations with progress reporting.
   The first registered migration is `sd-layout-v1`. Finish storage setup
   and build the gallery indexes.
4. Read dashboard configuration, load assets, build the dashboard, and
   start the usual network/services.

The existing settings/NVS/credentials compatibility and healthy-runtime
portable-settings cleanup remain unchanged. The manager does not duplicate
NVS namespaces or store a global version flag.

## Adding a migration

Define a versioned `bootmigration::Task` containing a stable ID, a display
title, a read-only `needed()` probe, an idempotent `apply(progress)`
operation, a read-only `verify()` check, and an optional `commit()` to
write and verify a durable completion marker. The runner emits begin,
progress, verification, completion or failure events. The task can report
a stage name and item count using `progress.update(label, done, total)`.
Keep labels alive for the duration of the synchronous callback.

Register SD tasks in `s_sdMigrations` in dependency order, or add a registry
for another storage owner to `bootmigration::runBeforeDashboard()` after
its storage is mounted. Use `runGuarded()` with the supplied observer.
Only run operations when needed; probe the actual on-disk state, not just
the firmware version. Scope markers to the data being migrated, so a
different SD card is not mistaken for an already migrated card.

Write completion markers only after the relevant files are verified.
Never overwrite conflicting user data, erase a card, or do a destructive
cleanup without verified replacement data. Do not launch network or UI
worker tasks from a migration. Long loops must yield and feed any
subscribed watchdog.

For the SD migration, whole-directory renames avoid copying large
wallpapers. Root and custom-folder paths are checked, successful weather
file moves are checked at each rename, and the weather scan completion
marker is verified. Pre-existing weather destinations are preserved and
their conflicting legacy files are left intact. This is a layout check,
not a full content checksum or physical media integrity test.

## Failure and restart policy

- One attempt per pending task per boot; stop dependent tasks on failure.
- Preserve the source files and use compatible paths on incomplete work.
- Report the error in the migration screen, serial log and storage status.
- A retained RTC in-progress guard defers a previously interrupted
  migration following a panic/watchdog reset. A deliberate reboot or power
  cycle permits resuming the idempotent operation.
- Never call restart inside the runner. No migration currently requires
  a reboot. A future migration requiring one must explicitly implement a
  verified durable completion and one-shot restart policy, including OTA
  image validation, before asking the application to reboot.

Test blank cards, upgrades, partial operations, collisions, interrupted
migration, repeated boots, unchanged Wi-Fi/settings, and normal startup on
every supported board. Host tests validate the pure runner and filesystem
logic; compile and physical display/card tests remain necessary.
