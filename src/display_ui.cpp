#include "debug_log.h"
#include "display_ui.h"
#include "config.h"
#include "tactula_settings.h"
#include "deck_ui.h"
#include "deck_touch.h"
#include "deck_sd.h"
#include "deck_sys.h"
#include <time.h>
#if defined(BOARD_IS_JC8012P4A1C)
#include "p4_board.h"
#include <esp_system.h>
#endif

static ScreenState s_screen = SCREEN_SPLASH;

ScreenState getScreenState() { return s_screen; }
void setScreenState(ScreenState state) {
  if (s_screen == state) return;
  s_screen = state;
  refreshBacklightControl();
}

// ---------------------------------------------------------------------------
//  Backlight
// ---------------------------------------------------------------------------
static uint8_t lastAppliedBrightness = 0;
static bool g_night_active = false;
static bool g_led_night = false;
static bool g_time_valid = false;
static bool g_backlight_refresh = true;
static bool g_idle_sleep = false;
static uint8_t g_idle_level = 0;  // backlight cap while idle-asleep, 0 = off
static bool g_night_window = false;
static bool inNightWindow(uint16_t minute, uint16_t start, uint16_t end);
static bool g_wake_presence = false;
static uint32_t g_last_backlight_check_ms = 0;

// Idle sleep fades; every other change is instant.
static int16_t g_target = -1;
static uint16_t g_next_fade_ms = 0;
static uint8_t g_fade_from = 0;
static uint32_t g_fade_start = 0;
static uint16_t g_fade_ms = 0;
constexpr uint16_t SLEEP_FADE_MS = 1500;
constexpr uint16_t WAKE_FADE_MS = 250;

// A touch on a 0% screen lights it at 10% until a minute after the last touch.
static bool g_peek = false;
static uint32_t g_peek_ms = 0;
constexpr uint8_t PEEK_LEVEL = 26;
constexpr uint32_t PEEK_MS = 60000;

void setBacklight(uint8_t level) {
#if defined(BOARD_IS_JC8012P4A1C)
  p4Board::setBacklight(level);
#else
  analogWrite(BACKLIGHT_PIN, level);
#endif
  lastAppliedBrightness = level;
}

uint8_t currentBacklightLevel() { return lastAppliedBrightness; }
bool nightBrightnessActive() { return g_night_active; }
bool ledNightActive() { return g_led_night; }
bool backlightTimeValid() { return g_time_valid; }
bool manualDisplayOff() { return manualDisplayOffSetting; }
bool manualNightActive() { return manualNightSetting; }
bool displaySleepingForTouch() { return manualDisplayOffSetting || g_idle_sleep || g_target == 0; }
bool idleSleepActive() { return g_idle_sleep; }
bool nightWakeActive() {
  return presenceSettings.nightWake && g_wake_presence && g_night_active && g_night_window && !manualNightSetting;
}
bool nightScreenOff() {
  return g_night_active && !backlightSettings.nightBrightness &&
         !(nightWakeActive() && presenceSettings.nightWakeLevel);
}

void setNightWakePresence(bool present) {
  if (present == g_wake_presence) return;
  g_wake_presence = present;
  if (presenceSettings.nightWake && g_night_window) g_next_fade_ms = present ? WAKE_FADE_MS : SLEEP_FADE_MS;
  refreshBacklightControl();
}

// Calculate the current scheduled interval's end in local time, including
// overnight schedules. An explicit OFF suppresses only this interval.
static uint32_t scheduledNightEnd(time_t epoch) {
  if (epoch < 1609459200 || !backlightSettings.nightEnabled) return 0;
  struct tm local;
  localtime_r(&epoch, &local);
  const uint16_t minute = local.tm_hour * 60 + local.tm_min;
  const uint16_t start = backlightSettings.nightStartMinute;
  const uint16_t end = backlightSettings.nightEndMinute;
  if (!inNightWindow(minute, start, end)) return 0;
  if (start > end && minute >= start) ++local.tm_mday;
  local.tm_hour = end / 60;
  local.tm_min = end % 60;
  local.tm_sec = 0;
  local.tm_isdst = -1;
  const time_t until = mktime(&local);
  return until > epoch && uint64_t(until) <= UINT32_MAX ? uint32_t(until) : 0;
}

void setManualNight(bool on) {
  const uint32_t end = scheduledNightEnd(time(nullptr));
  // ON within the schedule resumes scheduled behaviour, not a permanent
  // forced-on state. Outside the schedule, retain the existing manual mode.
  const bool manual = on && (manualNightSetting || !end);
  const uint32_t overrideUntil = on ? 0 : end;
  if (manualNightSetting != manual || nightOverrideUntil != overrideUntil) {
    manualNightSetting = manual;
    nightOverrideUntil = overrideUntil;
    saveManualNightSetting();
  }
  refreshBacklightControl();
}

void setManualDisplayOff(bool off) {
  if (manualDisplayOffSetting != off) {
    manualDisplayOffSetting = off;
    saveManualDisplayOffSetting();
  }
  refreshBacklightControl();
}

void setIdleSleep(bool sleep, uint8_t level) {
  if (sleep == g_idle_sleep && (!sleep || level == g_idle_level)) return;
  if (sleep != g_idle_sleep) g_next_fade_ms = sleep ? SLEEP_FADE_MS : WAKE_FADE_MS;
  g_idle_sleep = sleep;
  g_idle_level = level;
  refreshBacklightControl();
}

void wakeDisplay() {
  setManualDisplayOff(false);
  setIdleSleep(false, 0);
  refreshBacklightControl();
}

void wakeDisplayFromTouch() {
  g_peek = true;
  g_peek_ms = millis();
  wakeDisplay();
}

void refreshBacklightControl() { g_backlight_refresh = true; }

// start == end is no interval; start > end wraps past midnight.
static bool inNightWindow(uint16_t minute, uint16_t start, uint16_t end) {
  if (start < end) return minute >= start && minute < end;
  if (start > end) return minute >= start || minute < end;
  return false;
}

void updateBacklightControl() {
#if defined(BOARD_IS_WAVESHARE_7B)
  p4Board::pollPanelSleepTrial();
#endif
#if defined(BOARD_IS_JC8012P4A1C)
  if (deckScanoutHoldActive() || !p4Board::hasPresentedFrame()) return;
#endif
  // An update or migration progress screen must be visible even when normal brightness is
  // zero. Do not mutate saved/manual/night/idle settings.
  if (getScreenState() == SCREEN_MIGRATION) {
    const uint8_t bootBrightness = brightness ? brightness : 153;
    g_fade_ms = g_next_fade_ms = 0;
    if (g_target != bootBrightness || lastAppliedBrightness != bootBrightness) {
      g_target = bootBrightness;
      setBacklight(bootBrightness);
    }
    g_backlight_refresh = true;
    return;
  }
  if (getScreenState() == SCREEN_OTA_UPDATE) {
    g_fade_ms = 0;
    g_next_fade_ms = 0;
    if (g_target != 255 || lastAppliedBrightness != 255) {
      debugSerial.println("Display: OTA backlight override 100%");
      g_target = 255;
      setBacklight(255);
    }
    // Re-evaluate normal brightness as soon as the OTA screen is dismissed.
    g_backlight_refresh = true;
    return;
  }
#if defined(BOARD_IS_WAVESHARE_7B)
  // The splash, connection/IP and provisioning screens must be readable even
  // if a saved OFF/night setting would otherwise leave the panel dark. Do
  // not change that setting. Apply immediately: boot may block while loading
  // the dashboard, so a fade would leave the first splash dim.
  if (getScreenState() != SCREEN_DECK) {
    // Use the persisted normal brightness slider, not the effective zero
    // from screen-off/night mode. Only a saved slider value of zero needs
    // a visible fallback; the configured setting itself is never changed.
    const uint8_t bootBrightness = brightness ? brightness : 153;
    g_fade_ms = 0;
    g_next_fade_ms = 0;
    if (g_target != bootBrightness || lastAppliedBrightness != bootBrightness) {
      debugSerial.printf("Display: Waveshare startup backlight override %u/255\n",
                         (unsigned)bootBrightness);
      g_target = bootBrightness;
      setBacklight(bootBrightness);
    }
    // The transition to the dashboard restores the actual saved mode.
    g_backlight_refresh = true;
    return;
  }
#endif
  const uint32_t nowMs = millis();
  if (g_fade_ms) {
    const uint32_t t = nowMs - g_fade_start;
    if (t >= g_fade_ms) {
      g_fade_ms = 0;
      setBacklight((uint8_t)g_target);
    } else {
      const uint8_t level = g_fade_from + ((int)g_target - g_fade_from) * (int)t / g_fade_ms;
      if (level != lastAppliedBrightness) setBacklight(level);
    }
  }
  if (!g_backlight_refresh && nowMs - g_last_backlight_check_ms < 1000) return;
  g_backlight_refresh = false;
  g_last_backlight_check_ms = nowMs;

  const time_t epoch = time(nullptr);
  g_time_valid = epoch >= 1609459200;  // 2021-01-01, safely past an unsynced epoch
  bool nightWindow = false;
  g_led_night = false;
  if (g_time_valid) {
    struct tm localTime;
    localtime_r(&epoch, &localTime);
    const uint16_t minute = localTime.tm_hour * 60 + localTime.tm_min;
    if (backlightSettings.nightEnabled)
      nightWindow = inNightWindow(minute, backlightSettings.nightStartMinute,
                                  backlightSettings.nightEndMinute);
    g_led_night = ledSettings.nightEnabled &&
                  inNightWindow(minute, ledSettings.nightStartMinute, ledSettings.nightEndMinute);
  }
  g_night_window = nightWindow;
  if (nightOverrideUntil && g_time_valid &&
      (!nightWindow || epoch >= time_t(nightOverrideUntil))) {
    nightOverrideUntil = 0;
    saveManualNightSetting();
  }
  g_night_active = manualNightSetting || (nightWindow && !nightOverrideUntil);

  uint8_t target = g_night_active ? backlightSettings.nightBrightness : brightness;
  if (nightWakeActive()) target = max(target, presenceSettings.nightWakeLevel);
  if (g_peek) {
    uint32_t last = deck::touchLastActivity();
    if ((int32_t)(last - g_peek_ms) < 0) last = g_peek_ms;
    if (nowMs - last >= PEEK_MS) {
      g_peek = false;
      g_next_fade_ms = SLEEP_FADE_MS;
    } else if (!target) {
      target = PEEK_LEVEL;
    }
  }
  if (g_idle_sleep) target = min(target, g_idle_level);
  if (manualDisplayOffSetting) target = 0;
#if defined(BOARD_IS_JC8012P4A1C)
  const uint16_t fade = g_target < 0 && target > 0 ? 300 : g_next_fade_ms;
#else
  const uint16_t fade = g_next_fade_ms;
#endif
  g_next_fade_ms = 0;
  if (target == g_target) return;
#if defined(BOARD_IS_JC8012P4A1C)
  debugSerial.printf("Display: P4 backlight target t=%ums %d->%u fade=%ums\n",
                     (unsigned)nowMs, (int)g_target, (unsigned)target, (unsigned)fade);
#endif
  g_target = target;
  if (fade) {
    g_fade_from = lastAppliedBrightness;
    g_fade_start = nowMs;
    g_fade_ms = fade;
  } else {
    g_fade_ms = 0;
    setBacklight(target);
  }
}

// ---------------------------------------------------------------------------
//  Init
// ---------------------------------------------------------------------------
void displayTick() {
  deckTick();
#if defined(BOARD_IS_JC8012P4A1C)
  // The splash loop also ticks the display during setup, before loop() starts.
  if (g_target < 0 || g_fade_ms
#if defined(BOARD_IS_WAVESHARE_7B)
      || (getScreenState() != SCREEN_DECK && g_backlight_refresh)
#endif
  ) updateBacklightControl();
#endif
}

static void showMigration(const bootmigration::Event& event) {
  deckShowMigrationProgress(event);
  // Allow a result/error to be seen before the normal splash resumes.
  if (event.state == bootmigration::State::Complete) delay(500);
  if (event.state == bootmigration::State::Failed) delay(1000);
}

void initDisplay() {
  // Panel bring-up wants the rails settled after power-on.
  delay(500);
  if (!deckBegin(dispSettings.rotation)) {
    debugSerial.println("Display: deck pipeline init FAILED");
#if defined(BOARD_IS_JC8012P4A1C)
    deck::wallStorageBegin();
#endif
    bootmigration::runBeforeDashboard();
    return;
  }
#if defined(BOARD_IS_JC8012P4A1C)
  // Switch off the light before a software reset stops panel scanout.
  const esp_err_t err = esp_register_shutdown_handler(p4Board::blankBacklightForRestart);
  if (err != ESP_OK) {
    debugSerial.printf("Display: could not register P4 shutdown handler: %s\n", esp_err_to_name(err));
  }
  deckShowBootSplash("Mounting storage...");
  const uint32_t started = millis();
  while (!p4Board::hasPresentedFrame() && millis() - started < 250) delay(1);
  updateBacklightControl();
  deck::wallStorageBegin();
#else
  // Configure the S3 backlight GPIO before migration can attach PWM. Calling
  // pinMode again after analogWrite would detach the LEDC peripheral.
  pinMode(BACKLIGHT_PIN, OUTPUT);
#endif
  bootmigration::runBeforeDashboard(showMigration);
  if (getScreenState() == SCREEN_MIGRATION) {
    setScreenState(SCREEN_SPLASH);
    deck::sysScreenSync(SCREEN_SPLASH);
#if !defined(BOARD_IS_JC8012P4A1C)
    // The migration override used the normal brightness, which may equal
    // the saved target. Force a hardware write when restoring normal policy.
    g_target = -1;
#endif
  }
  deckLoadDashboard();
  displayTick();
#if !defined(BOARD_IS_JC8012P4A1C)
  refreshBacklightControl();
  updateBacklightControl();
#endif
}

void applyDisplaySettings() {
  deckApplyTheme(dispSettings.theme);
  deckApplyRotation(dispSettings.rotation);
}
