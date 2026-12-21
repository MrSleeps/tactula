// System screens (splash, WiFi setup, connecting, connected, firmware update)
// drawn by LVGL on the system layer, over the deck pages. Loop task only.
#ifndef DECK_SYS_H
#define DECK_SYS_H

#include <Arduino.h>
#include "display_ui.h"
#include "boot_migration.h"

namespace deck {

// Show the screen for this state (SCREEN_DECK hides it). Cheap when nothing
// changed; called from every deckTick().
void sysScreenSync(ScreenState state);
#if defined(BOARD_IS_JC8012P4A1C)
void sysSplashStatus(const char* status);
#endif
void sysMigrationStatus(const bootmigration::Event& event);
// Rebuild the screen that is up (new logical size, or a fresh OTA attempt).
void sysScreenRelayout();
// Firmware update screen. total 0 = size unknown.
void sysOtaProgress(uint32_t done, uint32_t total);
void sysOtaResult(bool ok, const char* message);
void sysOtaStatus(const char* message);

}  // namespace deck

#endif  // DECK_SYS_H
