#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
#include "deck_modules.h"
#include "deck_extensions.h"
#endif
// TouchDeck - firmware entry point.
// Boot: settings -> display (splash) -> WiFi (STA or AP setup) -> web/OTA
// server -> Home Assistant-powered deck pages. No PC companion is needed.
#include "debug_log.h"
#include "runtime_diagnostics.h"
#include "p4_trace.h"
#include <Arduino.h>
#include <esp_task_wdt.h>
#include <esp_heap_caps.h>
#include <atomic>
#include "config.h"
#include "display_ui.h"
#include "tactula_settings.h"
#include "wifi_manager.h"
#include "web_server.h"
#include "led.h"
#include "haptic.h"
#include "audio.h"
#include "crash_log.h"
#include "deck_mqtt.h"
#include "deck_daily.h"
#include "deck_sd.h"
#include "deck_updates.h"
#include "tls_psram.h"
#include <esp_ota_ops.h>
#include "ota_flash_guard.h"
#if defined(BOARD_IS_JC8012P4A1C)
#include "p4_board.h"
#include <driver/usb_serial_jtag.h>
#include <driver/usb_serial_jtag_vfs.h>
#if defined(BOARD_IS_WAVESHARE_7B) && (!defined(ARDUINO_USB_CDC_ON_BOOT) || ARDUINO_USB_CDC_ON_BOOT != 0)
#error "Waveshare USB Serial/JTAG console requires Arduino USB CDC on boot disabled"
#endif
#endif
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
#include "deck_office_bambu.h"
#endif

// Loop-task watchdog: an indefinite block in loop() panics after
// WDT_TIMEOUT_S with a backtrace and reboots (/api/status then reports
// reset_reason "task_wdt"). Every legitimate blocking path finishes far
// below this bound.
static const uint32_t WDT_TIMEOUT_S = 30;
static bool sOtaBootValidationPending = false;

// LVGL rendering and the Glass bake left under 1 KB of the default 8 KB.
#if defined(BOARD_IS_JC8012P4A1C)
SET_LOOP_TASK_STACK_SIZE(24 * 1024);

struct ScanoutSample {
  uint32_t atMs, frames, underruns;
};
static ScanoutSample sampleScanout() {
  return {millis(), p4Board::scanoutFrames(), p4Board::scanoutUnderruns()};
}
static void logScanout(const char* phase, const ScanoutSample& before) {
  if (p4Board::liveReloadActive()) {
    debugSerial.printf("P4 scanout %s: hardware reload active; IRQ frame counter unavailable\n", phase);
    return;
  }
  const ScanoutSample after = sampleScanout();
  debugSerial.printf("P4 scanout %s: %lu frames in %lu ms, %lu underruns\n", phase,
                     (unsigned long)(after.frames - before.frames),
                     (unsigned long)(after.atMs - before.atMs),
                     (unsigned long)(after.underruns - before.underruns));
}
static ScanoutSample sDeckHandoff = {};
static bool sDeckHandoffPending = false;
#else
SET_LOOP_TASK_STACK_SIZE(12 * 1024);
#endif

// Allocation callback runs under heap pressure: no logging, heap queries or allocation.
static std::atomic<uint32_t> sHeapFailures{0};
static std::atomic<uint32_t> sHeapFailedSize{0};
static std::atomic<uint32_t> sHeapFailedCaps{0};
// ESP-IDF passes static allocator function names (e.g. __func__). Retain
// only the pointer in the hook; logging and heap queries happen later.
static std::atomic<const char*> sHeapFailedFunction{nullptr};

static void heapAllocationFailed(size_t size, uint32_t caps, const char* functionName) {
  sHeapFailedSize.store(static_cast<uint32_t>(size), std::memory_order_relaxed);
  sHeapFailedCaps.store(caps, std::memory_order_relaxed);
  sHeapFailedFunction.store(functionName, std::memory_order_relaxed);
  sHeapFailures.fetch_add(1, std::memory_order_relaxed);
}

uint32_t heapAllocationFailureCount() {
  return sHeapFailures.load(std::memory_order_relaxed);
}

void logDmaHeap(const char* phase, const char* detail) {
  if (!debugLogActive()) return;
  constexpr uint32_t dma = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
  const uint32_t failures = heapAllocationFailureCount();
  const char* functionName = sHeapFailedFunction.load(std::memory_order_relaxed);
  debugSerial.printf("Heap DMA %s%s%s: t=%lu free=%u min=%u largest=%u failures=%u last_size=%u last_caps=0x%x last_function=%s\n",
      phase, detail ? " " : "", detail ? detail : "",
      (unsigned long)millis(),
      (unsigned)heap_caps_get_free_size(dma),
      (unsigned)heap_caps_get_minimum_free_size(dma),
      (unsigned)heap_caps_get_largest_free_block(dma),
      (unsigned)failures,
      (unsigned)sHeapFailedSize.load(std::memory_order_relaxed),
      (unsigned)sHeapFailedCaps.load(std::memory_order_relaxed),
      functionName ? functionName : "-");
}

// Post-mortem breadcrumb for the silent-hang investigation: after the task
// watchdog (see main.cpp) fires, the next boot reports "task_wdt"/"panic"
// here, distinguishing a wedged loop task from a plain power cycle.
const char* resetReasonName() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "poweron";
    case ESP_RST_EXT:      return "external";
    case ESP_RST_SW:       return "software";
    case ESP_RST_PANIC:    return "panic";
    case ESP_RST_INT_WDT:  return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT:      return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO:     return "sdio";
    default:               return "unknown";
  }
}

static void logHeap(const char* phase) {
  constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  constexpr uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  debugSerial.printf("Heap %s: internal free=%u min=%u largest=%u; PSRAM free=%u min=%u largest=%u; failed attempts=%u last_size=%u last_caps=0x%x; loop_stack_hwm=%u\n",
      phase,
      (unsigned)heap_caps_get_free_size(internal),
      (unsigned)heap_caps_get_minimum_free_size(internal),
      (unsigned)heap_caps_get_largest_free_block(internal),
      (unsigned)heap_caps_get_free_size(external),
      (unsigned)heap_caps_get_minimum_free_size(external),
      (unsigned)heap_caps_get_largest_free_block(external),
      (unsigned)sHeapFailures.load(std::memory_order_relaxed),
      (unsigned)sHeapFailedSize.load(std::memory_order_relaxed),
      (unsigned)sHeapFailedCaps.load(std::memory_order_relaxed),
      (unsigned)uxTaskGetStackHighWaterMark(nullptr));
  logDmaHeap(phase);
}

// Called only by the loop owner with debug logging enabled. No heap
// walking, allocation hooks, new task or access to worker-owned buffers.
static void logMemoryBreakdown(const char* phase) {
  MemoryBreakdown breakdown{};
  deck::panelMemoryBreakdown(breakdown);
  deck::wallMemoryBreakdown(breakdown);
  deckui::uiMemoryBreakdown(breakdown);
  deckui::frameMemoryBreakdown(breakdown);
  constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  constexpr uint32_t external = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  const size_t totalInternal = heap_caps_get_total_size(internal);
  const size_t freeInternal = heap_caps_get_free_size(internal);
  const size_t totalPsram = heap_caps_get_total_size(external);
  const size_t freePsram = heap_caps_get_free_size(external);
  const size_t usedInternal = totalInternal >= freeInternal ? totalInternal - freeInternal : 0;
  const size_t usedPsram = totalPsram >= freePsram ? totalPsram - freePsram : 0;
  static const char* const names[MemoryGroupCount] = {
    "lvgl", "scanout", "staging", "spi_dma", "wall_sharp", "wall_blur",
    "page_snapshots", "glass", "quick_panel", "photo_frame"
  };
  size_t knownInternal = 0, knownPsram = 0;
  debugSerial.printf("Memory breakdown %s (bytes; live buffer payload, not allocator footprint)\n", phase);
  for (unsigned i = 0; i < MemoryGroupCount; ++i) {
    const auto& b = breakdown.groups[i];
    knownInternal += b.internal;
    knownPsram += b.psram;
    debugSerial.printf("  %s: internal=%u psram=%u\n", names[i],
        (unsigned)b.internal, (unsigned)b.psram);
  }
  debugSerial.printf("  internal: total=%u free=%u used=%u attributed=%u remainder=%ld\n",
      (unsigned)totalInternal, (unsigned)freeInternal, (unsigned)usedInternal,
      (unsigned)knownInternal, (long)usedInternal - (long)knownInternal);
  debugSerial.printf("  psram: total=%u free=%u used=%u attributed=%u remainder=%ld\n",
      (unsigned)totalPsram, (unsigned)freePsram, (unsigned)usedPsram,
      (unsigned)knownPsram, (long)usedPsram - (long)knownPsram);
  // Remainder includes SDK/driver overhead, LVGL objects, fonts, HA,
  // extension memory and worker scratch. Live heap values can change
  // concurrently; a negative remainder is visible rather than clamped.
}

void setup() {
#if defined(BOARD_IS_JC8012P4A1C)
  p4Board::prepareBacklight();
#endif
  #if defined(BOARD_IS_WAVESHARE_7B)
  Serial.setRxBufferSize(4096);
  #endif
  Serial.begin(115200);
#if defined(BOARD_IS_JC8012P4A1C)
  // Both P4 targets own the native USB Serial/JTAG console via IDF.
  // Arduino's CDC-on-boot is disabled by the board configuration.
  if (!usb_serial_jtag_is_driver_installed()) {
    usb_serial_jtag_driver_config_t usb = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    usb.tx_buffer_size = 2048;
    (void)usb_serial_jtag_driver_install(&usb);
  }
  if (usb_serial_jtag_is_driver_installed()) usb_serial_jtag_vfs_use_driver();
  p4Board::begin();
#endif
  debugLogBegin();
  delay(200);
  debugSerial.println();
  debugSerial.println(PRODUCT_NAME " " FW_VERSION " boot");
#if defined(BOARD_IS_JC8012P4A1C)
  debugSerial.println(usb_serial_jtag_is_driver_installed()
      ? "USB console: native Serial/JTAG driver active"
      : "USB console: driver unavailable, using Arduino Serial");
#endif
#if defined(BOARD_IS_WAVESHARE_7B)
  debugSerial.println("Waveshare wallpaper: paced background preparation with headroom guard");
#elif defined(BOARD_IS_JC8012P4A1C)
  debugSerial.println("P4 wallpaper: compressed JPEG staging");
#endif
  debugSerial.printf("Reset reason: %d\n", (int)esp_reset_reason());
  crashLogBegin();
  // Keep scarce internal RAM for DMA and WiFi: small objects alone stay internal.
  heap_caps_malloc_extmem_enable(128);
  if (heap_caps_register_failed_alloc_callback(heapAllocationFailed) != ESP_OK)
    debugSerial.println("Heap: failed to register allocation callback");
#if defined(BOARD_IS_WAVESHARE_7B)
  // The Waveshare SDK has reported a zero SPIRAM low-water mark even
  // before the display or network starts. Try IDF's native local monitor
  // once, after the heaps are available but before application services.
  // This resets the minimum window for ALL registered heaps, not just
  // SPIRAM. Other boards keep their original boot minima.
  constexpr uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  constexpr uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  const size_t psramFreeBefore = heap_caps_get_free_size(psramCaps);
  const size_t psramMinBefore = heap_caps_get_minimum_free_size(psramCaps);
  if (psramFreeBefore > 0 && psramMinBefore == 0) {
    const size_t internalMinBefore = heap_caps_get_minimum_free_size(internalCaps);
    const esp_err_t result = heap_caps_monitor_local_minimum_free_size_start();
    const size_t psramMinAfter = heap_caps_get_minimum_free_size(psramCaps);
    const size_t internalMinAfter = heap_caps_get_minimum_free_size(internalCaps);
    debugSerial.printf("Heap: Waveshare local minimum trial result=%s free=%u PSRAM min=%u->%u internal min=%u->%u\\n",
        esp_err_to_name(result), (unsigned)psramFreeBefore,
        (unsigned)psramMinBefore, (unsigned)psramMinAfter,
        (unsigned)internalMinBefore, (unsigned)internalMinAfter);
    if (result == ESP_OK && psramMinAfter == 0) {
      // No improvement: restore the original minima rather than changing
      // the monitoring window for internal RAM unnecessarily.
      const esp_err_t stop = heap_caps_monitor_local_minimum_free_size_stop();
      debugSerial.printf("Heap: local minimum trial did not restore PSRAM minimum; stop=%s\\n",
          esp_err_to_name(stop));
    } else if (result == ESP_OK) {
      debugSerial.println("Heap: local minimum tracking active from application setup (all heaps)");
    }
  }
#endif
  if (debugLogActive()) logHeap("boot");

  // Configure TLS before any network task can start in either edition.
  if (!tlsPsramInstall()) debugSerial.println("TLS: could not install PSRAM allocator");

  // Archive the old crash record first to free NVS space for migration metadata.
  crashLogStorageBegin();
  loadSettings();
  firmwareUpdate::begin();
  const esp_partition_t* runningOta = esp_ota_get_running_partition();
  esp_ota_img_states_t runningState;
  if (runningOta &&
      esp_ota_get_state_partition(runningOta, &runningState) == ESP_OK &&
      runningState == ESP_OTA_IMG_PENDING_VERIFY) {
    sOtaBootValidationPending = true;
    debugSerial.println("OTA: validating newly booted image");
  }
#if !defined(BOARD_IS_JC8012P4A1C)
  deck::wallStorageBegin();
#endif
  setScreenState(SCREEN_SPLASH);
  initDisplay();
  logDmaHeap("display ready");

#if defined(BOARD_IS_JC8012P4A1C)
  p4Board::enableRadio();
#endif
  startWiFiDuringSplash();        // kick off a background STA connect
  unsigned long splashStart = millis();
  while (millis() - splashStart < 800) {
    displayTick();
    delay(20);
  }

  initWiFi();                     // blocks until STA connects or AP comes up
  logDmaHeap("WiFi/HA ready");
#if defined(BOARD_IS_JC8012P4A1C)
  const ScanoutSample beforeServices = sampleScanout();
#endif
  initWebServer();
  initLed();
  initHaptic();
  audioInit();
  mqttBegin();
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
  deck::modulesBegin();
#endif
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
  deck::officeBambuBegin();
#endif

  if (isWiFiConnected()) {
#if defined(BOARD_IS_JC8012P4A1C)
    logScanout("connected screen / service startup", beforeServices);
    sDeckHandoff = sampleScanout();
    sDeckHandoffPending = true;
#endif
    setScreenState(SCREEN_DECK);
  }

  // Subscribe only after the blocking boot phases; loop() feeds it every pass.
  // The Arduino core usually arrives with the TWDT already initialized, so
  // fall back to reconfigure when init reports that state.
  const esp_task_wdt_config_t wdtConfig = {
    .timeout_ms = WDT_TIMEOUT_S * 1000,
    .idle_core_mask = 0,
    .trigger_panic = true,
  };
  esp_err_t wdt = esp_task_wdt_reconfigure(&wdtConfig);
  if (wdt == ESP_ERR_INVALID_STATE) wdt = esp_task_wdt_init(&wdtConfig);
  if (wdt == ESP_OK && esp_task_wdt_status(nullptr) == ESP_ERR_NOT_FOUND)
    wdt = esp_task_wdt_add(nullptr);
  if (wdt != ESP_OK)
    debugSerial.printf("Watchdog setup failed: %s\n", esp_err_to_name(wdt));
  if (debugLogActive()) {
    logDmaHeap("services ready");
    logMemoryBreakdown("startup");
  }
}

void loop() {
  static const uint32_t healthyLoopStart = millis();
#if defined(BOARD_IS_JC8012P4A1C)
  const uint32_t recoveryLoopStart = healthyLoopStart;
#endif
  esp_task_wdt_reset();
  static uint32_t lastHeapLog = 0;
  if (debugLogActive() && millis() - lastHeapLog >= 60000) {
    lastHeapLog = millis();
    logHeap("runtime");
    logMemoryBreakdown("runtime");
  }
  // Explicit HA install is a foreground maintenance operation, like a
  // multipart web upload. Keep only OTA progress/MQTT state and the watchdog
  // running on the loop; do not start new portal, extension or wallpaper jobs.
  if (firmwareUpdate::foregroundTick()) {
    delay(5);
    return;
  }
  p4Trace::run(p4Trace::Stage::Wifi, [] { handleWiFi(); });
  p4Trace::run(p4Trace::Stage::Web, [] { handleWebServer(); });
  p4Trace::run(p4Trace::Stage::Ota, [] { firmwareUpdate::tick(); });

  // Finish boot/connect transitions.
  ScreenState s = getScreenState();
  if (isWiFiConnected() &&
      (s == SCREEN_SPLASH || s == SCREEN_CONNECTING_WIFI ||
       s == SCREEN_WIFI_CONNECTED)) {
#if defined(BOARD_IS_JC8012P4A1C)
    sDeckHandoff = sampleScanout();
    sDeckHandoffPending = true;
#endif
    setScreenState(SCREEN_DECK);
  }

  p4Trace::run(p4Trace::Stage::Backlight, [] { updateBacklightControl(); });
  // After the backlight: the LED reads the level the panel just settled on.
  ledTick();
  displayTick();
  // An MQTT request may have been accepted by this very display tick.
  if (firmwareUpdate::foregroundActive()) return;
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
  p4Trace::run(p4Trace::Stage::Extensions, [] { deck::modulesTick(); });
#endif
#if defined(BOARD_IS_JC8012P4A1C)
  // Only clear the persistent provisional flag after the web/application
  // loop has survived startup and at least one image was presented.
#if defined(BOARD_IS_WAVESHARE_7B)
  p4Board::pollDmaHealth();
#else
  if (millis() - recoveryLoopStart >= 60000U) p4Board::confirmDmaBoot();
#endif
  // The panel task presents the first dashboard frame asynchronously.
  if (sDeckHandoffPending && millis() - sDeckHandoff.atMs >= 250) {
    sDeckHandoffPending = false;
    logScanout("first dashboard frames", sDeckHandoff);
  }
#endif
  p4Trace::run(p4Trace::Stage::Daily, [] { deck::dailyPoll(); });
  // If this bootloader supports OTA rollback, keep the just-booted image
  // provisional until the normal application loop remains healthy for 60s.
  if (sOtaBootValidationPending && millis() >= 60000) {
    if (otaFlash::run([]{ return esp_ota_mark_app_valid_cancel_rollback(); }) == ESP_OK) {
      debugSerial.println("OTA: new firmware verified after healthy runtime");
      sOtaBootValidationPending = false;
    }
  }
  // Do not remove legacy values on a provisional OTA boot, during update
  // activity or before the dashboard has survived one minute of loop runtime.
  if (portableSettingsNeedsMaintenance() &&
      millis() - healthyLoopStart >= 60000U &&
      !sOtaBootValidationPending && getScreenState() == SCREEN_DECK && !webOtaBusy()
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
      && !deck::extensionBusy() && !deck::extensionTransitioning()
#endif
      ) {
    const auto update = firmwareUpdate::snapshot();
    esp_ota_img_states_t state;
    const auto* running = esp_ota_get_running_partition();
    const bool unsafeImage = running &&
      esp_ota_get_state_partition(running, &state) == ESP_OK &&
      (state == ESP_OTA_IMG_NEW || state == ESP_OTA_IMG_PENDING_VERIFY ||
       state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED);
    if (!unsafeImage && !update.downloading && !update.staged && !update.remoteInstalling)
      finishPortableSettingsMigration();
  }
#if defined(TOUCHDECK_FEATURE_BAMBU) && TOUCHDECK_FEATURE_BAMBU
  p4Trace::run(p4Trace::Stage::PrinterService, [] { deck::officeBambuTick(); });
#endif
#if defined(BOARD_IS_JC8012P4A1C)
  // A recovered device retries the optimised driver once, without a user
  // pressing anything. Wait for a full minute of application-loop runtime
  // and never interrupt a provisional image or an active update.
  if (millis() - recoveryLoopStart >= 60000U &&
      !sOtaBootValidationPending && getScreenState() == SCREEN_DECK &&
      !webOtaBusy()
#if defined(TACTULA_MODULE_EXPERIMENT) && TACTULA_MODULE_EXPERIMENT
      && !deck::extensionBusy() && !deck::extensionTransitioning()
#endif
      ) {
    const auto ota = firmwareUpdate::snapshot();
    if (!ota.downloading && !ota.staged && !ota.remoteInstalling) {
#if defined(BOARD_IS_WAVESHARE_7B)
      p4Board::confirmDmaBoot();
#endif
      if (p4Board::rearmDmaRecovery()) {
        debugSerial.println("Deck: restarting once to restore live DMA automatically");
        // Preserve the reason for a deliberate reset on the USB console.
        if (usb_serial_jtag_is_driver_installed()) {
          (void)usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(50));
        } else {
          Serial.flush();
        }
        ESP.restart();
      }
    }
  }
#endif
}
