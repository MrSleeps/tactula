#pragma once

namespace deck {
// SD paths are selected once, immediately after mounting, before any assets
// are opened. Keep the legacy layout available if a rename cannot complete.
struct SdLayout {
  const char *root, *icons, *custom, *legacyCustom, *weather;
  const char *wall, *wallUpload, *wallDailyUpload;
  const char *wallOwn[2], *wallDaily[2], *wallCompanion[2];
  const char *sound, *voice, *wakeModel;
  const char *haList, *haListTemp, *haListBackup;
  const char *brandFont, *brandFontLvgl, *brandNames, *brandPending;
  const char *brandFontUpload, *brandNamesUpload;
  const char *iconIndex, *iconIndexTemp, *iconUpload;
};
#define TACTULA_SD_LAYOUT(root, indexName) { \
  root, root "/icons", root "/icons/custom", root "/icons/bedroom", root "/icons/weather", \
  root "/wall", root "/wall/upload.up", root "/wall/daily.up", \
  {root "/wall/l", root "/wall/p"}, {root "/wall/dl", root "/wall/dp"}, \
  {root "/wall/cl", root "/wall/cp"}, \
  root "/sound", root "/voice", root "/wake-model.tflite", \
  root "/ha_entities.json", root "/ha_entities.tmp", root "/ha_entities.bak", \
  root "/icons/cbi.otf", "B:" root "/icons/cbi.otf", root "/icons/cbi.names", root "/icons/cbi.pending", \
  root "/icons/cbi.otf.up", root "/icons/cbi.names.up", \
  root "/" indexName ".json", root "/" indexName ".tmp", root "/icons/.upload" \
}
constexpr SdLayout kTactulaSd = TACTULA_SD_LAYOUT("/tactula", ".custom-icons");
constexpr SdLayout kTouchdeckSd = TACTULA_SD_LAYOUT("/touchdeck", ".bedroom-icons");
#undef TACTULA_SD_LAYOUT

const SdLayout& sdLayout();
const char* sdCustomIconDir();
const char* sdMigrationStatus();

// Only merge the known weather-only tree introduced by the earlier v3 beta.
// Never overwrite files, delete nonempty directories, or recursively merge
// arbitrary user data. If both trees cannot safely be consolidated, continue
// using the old one and let the owner reconcile the conflict.
template <typename Fs, typename OnlyDirectory>
bool migrateSdRoot(Fs& fs, OnlyDirectory onlyDirectory) {
  if (!fs.exists(kTouchdeckSd.root))
    return fs.exists(kTactulaSd.root) || fs.mkdir(kTactulaSd.root);
  if (fs.exists(kTactulaSd.root)) {
    // Preflight the whole known beta layout before moving even the weather
    // folder. A real second data tree is a conflict, not a merge candidate.
    if (!onlyDirectory(kTactulaSd.root, "icons") ||
        (fs.exists(kTactulaSd.icons) && !onlyDirectory(kTactulaSd.icons, "weather"))) return false;
    if (fs.exists(kTactulaSd.weather)) {
      if (fs.exists(kTouchdeckSd.weather)) return false;
      if ((!fs.exists(kTouchdeckSd.icons) && !fs.mkdir(kTouchdeckSd.icons)) ||
          !fs.rename(kTactulaSd.weather, kTouchdeckSd.weather)) return false;
    }
    // rmdir will fail on any unexpected files. No data is erased.
    if (fs.exists(kTactulaSd.icons) && !fs.rmdir(kTactulaSd.icons)) return false;
    if (!fs.rmdir(kTactulaSd.root)) return false;
  }
  return fs.rename(kTouchdeckSd.root, kTactulaSd.root);
}

template <typename Fs>
bool migrateCustomIcons(Fs& fs, const SdLayout& paths) {
  if (!fs.exists(paths.legacyCustom)) return true;
  if (fs.exists(paths.custom)) return false;
  return fs.rename(paths.legacyCustom, paths.custom);
}
}  // namespace deck
