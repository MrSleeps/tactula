// SD icon ownership: user artwork and managed weather packs have separate roots.
#pragma once
#include <Arduino.h>
#include <cstring>
#include "deck_sd.h"

namespace deck {
constexpr char CUSTOM_ICON_DIR[] = "/touchdeck/icons/bedroom";
constexpr char WEATHER_ICON_DIR[] = "/tactula/icons/weather";
bool weatherAssetsMigrated();

inline bool weatherAssetName(const String& name) {
  if (name.length() < 8 || name.length() > 64 || !name.endsWith("_off.png")) return false;
  const char* prefixes[] = {"wc_sky_", "wc_outline_anim_", "wc_outline_hd_", "wc_fill_", "wc_flat_"};
  bool matches = false;
  for (const char* prefix : prefixes)
    if (name.startsWith(prefix) && name.length() > std::strlen(prefix) + 8) { matches = true; break; }
  if (!matches) return false;
  for (size_t i = 0; i < name.length() - 4; ++i) {
    const char c = name[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
  }
  return true;
}

inline String iconStoragePath(const String& name) {
  return String(weatherAssetName(name) ? WEATHER_ICON_DIR : CUSTOM_ICON_DIR) + "/" + name;
}

// An incomplete migration must never break a previously installed pack.
// Once complete, avoid extra SD existence probes on the UI hot path.
inline String iconReadPath(const String& name) {
  const String path = iconStoragePath(name);
  if (weatherAssetName(name) && !weatherAssetsMigrated() && !wallFs().exists(path)) {
    const String legacy = String(CUSTOM_ICON_DIR) + "/" + name;
    if (wallFs().exists(legacy)) return legacy;
  }
  return path;
}
}  // namespace deck
