#include "p4_board.h"

#include <chipguy_JC8012P4A1C_display.h>
#include <driver/gpio.h>
#include <esp_cache.h>
#include <hal/axi_icm_ll.h>
#include <atomic>
#include <Preferences.h>
#include <esp_system.h>
#include <esp_app_desc.h>
#include <nvs.h>
#include <cstring>
#include "debug_log.h"

#if defined(TACTULA_P4_CACHE_SAFE_SCANOUT)
#include "esp_memory_utils.h"
#include "esp_private/dw_gdma.h"
#include "esp_timer.h"

#if !CONFIG_LCD_DSI_ISR_CACHE_SAFE || !CONFIG_DW_GDMA_ISR_IRAM_SAFE
#error "P4 cache-safe scanout requires rebuilt ESP-IDF libraries"
#endif
#endif

#if defined(TACTULA_P4_MANAGED_BACKLIGHT)
extern "C" void tactula_p4_scanout_timing(uint32_t*, uint32_t*, uint32_t*);
#endif

namespace p4Board {
namespace {

JC8012P4A1C_Board board;
chipguy_JC8012P4A1C_display display(board);

// DSI starts scanning buffer 0. Render into the inactive buffer first.
uint8_t nextFramebuffer = 1;
bool flipPending = false;
const uint16_t* lastPresented = nullptr;
uint8_t* pendingNativeWrite = nullptr;
NativeScanoutWrite pendingNativeRanges = {};
size_t nextNativeRange = 0;
uint32_t backlightWrites = 0;
std::atomic<bool> firstFramePresented{false};
std::atomic<bool> liveReload{false};
// Preserve the original NVS values 0-2. Legacy (2) from older firmware
// is treated as a recoverable fallback once; explicit disable now has its
// own value. Persist each attempt BEFORE touching the DMA engine.
constexpr uint8_t DMA_AUTO = 0, DMA_PENDING = 1, DMA_RECOVERY = 2,
                  DMA_RETRY_READY = 3, DMA_RETRY_PENDING = 4,
                  DMA_LOCKED = 5, DMA_DISABLED = 6;
bool bootReloadPending = false;
bool recoveryBoot = false;
bool retryAttempt = false;
// Only the loop/boot owner reads or updates the persisted mode.
uint8_t currentBootMode = 0xff;
constexpr uint8_t modeForImage(uint8_t mode, bool changed) {
    return changed && mode != DMA_DISABLED ? DMA_AUTO : mode;
}
constexpr uint8_t modeAfterReset(uint8_t mode, bool normalReset) {
    return mode == DMA_PENDING ? (normalReset ? DMA_AUTO : DMA_RECOVERY) :
           mode == DMA_RETRY_PENDING ? (normalReset ? DMA_RETRY_READY : DMA_LOCKED) : mode;
}
static_assert(modeForImage(DMA_LOCKED, true) == DMA_AUTO);
static_assert(modeForImage(DMA_LOCKED, false) == DMA_LOCKED);
static_assert(modeForImage(DMA_DISABLED, true) == DMA_DISABLED);
static_assert(modeAfterReset(DMA_PENDING, false) == DMA_RECOVERY);
static_assert(modeAfterReset(DMA_RETRY_PENDING, false) == DMA_LOCKED);
static_assert(modeAfterReset(DMA_LOCKED, true) == DMA_LOCKED);
bool storeDmaBootMode(uint8_t mode) {
    Preferences prefs;
    if (!prefs.begin("p4dma", false)) return false;
    const bool ok = prefs.putUChar("bootmode", mode) == 1;
    prefs.end();
    if (ok) currentBootMode = mode;
    return ok;
}
bool armDmaBoot() {
    Preferences prefs;
    if (!prefs.begin("p4dma", false)) return false;
    uint8_t mode = prefs.getUChar("bootmode", DMA_AUTO);
    // The ELF identity changes even when two development builds have the same
    // displayed version. Keep explicit user disable across firmware changes.
    // Write the reset mode BEFORE the fingerprint; never enable live DMA
    // if persisting either fails. A missing fingerprint migrates old locks.
    const auto* app = esp_app_get_description();
    if (!app) { prefs.end(); return false; }
    uint8_t previous[sizeof(app->app_elf_sha256)]{};
    const bool hasIdentity = prefs.getBytesLength("elfsha") == sizeof(previous) &&
                             prefs.getBytes("elfsha", previous, sizeof(previous)) == sizeof(previous);
    const bool changed = !hasIdentity ||
                         std::memcmp(previous, app->app_elf_sha256, sizeof(previous)) != 0;
    if (changed) {
        mode = modeForImage(mode, true);
        // Use the native NVS API here so we can distinguish a full partition,
        // fragmentation or another write error from a simple Preferences failure.
        prefs.end();
        nvs_handle_t handle;
        esp_err_t err = nvs_open("p4dma", NVS_READWRITE, &handle);
        const char* stage = "open";
        if (err == ESP_OK) {
            stage = "bootmode";
            err = nvs_set_u8(handle, "bootmode", mode);
            if (err == ESP_OK) err = nvs_commit(handle);
            if (err == ESP_OK) {
                stage = "elfsha";
                err = nvs_set_blob(handle, "elfsha", app->app_elf_sha256, sizeof(previous));
                if (err == ESP_OK) err = nvs_commit(handle);
            }
            nvs_close(handle);
        }
        if (err != ESP_OK) {
            nvs_stats_t stats{};
            if (nvs_get_stats(nullptr, &stats) == ESP_OK)
                debugSerial.printf("Deck: P4 DMA guard NVS %s: %s; available=%u free=%u total=%u\n",
                    stage, esp_err_to_name(err), (unsigned)stats.available_entries,
                    (unsigned)stats.free_entries, (unsigned)stats.total_entries);
            else debugSerial.printf("Deck: P4 DMA guard NVS %s: %s\n", stage, esp_err_to_name(err));
            debugSerial.println("Deck: P4 DMA guard could not persist firmware identity; legacy retained");
            return false;
        }
        if (!prefs.begin("p4dma", false)) {
            debugSerial.println("Deck: P4 DMA guard could not reopen NVS; legacy retained");
            return false;
        }
        debugSerial.println("Deck: P4 DMA guard firmware identity changed; retry allowance reset (unless disabled)");
    }
    currentBootMode = mode;
    const auto reason = esp_reset_reason();
    // A requested restart (including OTA) or power cycle is not evidence
    // that the display driver crashed. Other interrupted attempts fall back.
    const bool normalReset = reason == ESP_RST_SW || reason == ESP_RST_POWERON ||
                             reason == ESP_RST_EXT || reason == ESP_RST_DEEPSLEEP;
    mode = modeAfterReset(mode, normalReset);

    if (mode == DMA_RECOVERY || mode == DMA_LOCKED || mode == DMA_DISABLED) {
        const bool saved = prefs.putUChar("bootmode", mode) == 1;
        prefs.end();
        currentBootMode = saved ? mode : 0xff;
        recoveryBoot = saved && mode == DMA_RECOVERY;
        debugSerial.println(mode == DMA_RECOVERY ?
            "Deck: P4 boot DMA legacy (automatic recovery)" :
            mode == DMA_LOCKED ?
            "Deck: P4 boot DMA legacy (automatic retry failed)" :
            "Deck: P4 boot DMA legacy (explicitly disabled)");
        return false;
    }
    if (mode != DMA_AUTO && mode != DMA_RETRY_READY) {
        prefs.end();
        debugSerial.println("Deck: P4 boot DMA legacy (unknown boot state)");
        return false;
    }
    retryAttempt = mode == DMA_RETRY_READY;
    const uint8_t pending = retryAttempt ? DMA_RETRY_PENDING : DMA_PENDING;
    const bool ok = prefs.putUChar("bootmode", pending) == 1;
    prefs.end();
    currentBootMode = ok ? pending : 0xff;
    if (ok && retryAttempt) debugSerial.println("Deck: P4 automatic live DMA retry");
    return ok;
}
constexpr gpio_num_t backlightPin = static_cast<gpio_num_t>(JC8012P4A1C_Board::LCD_BACKLIGHT_PIN);

void driveBacklightLow() {
    gpio_set_level(backlightPin, 0);
    gpio_config_t config = {};
    config.pin_bit_mask = 1ULL << backlightPin;
    config.mode = GPIO_MODE_OUTPUT;
    config.pull_down_en = GPIO_PULLDOWN_ENABLE;
    gpio_config(&config);
}

bool flushNativeWrite() {
    if (!pendingNativeWrite) return true;
    while (nextNativeRange < pendingNativeRanges.count) {
        const auto& range = pendingNativeRanges.ranges[nextNativeRange];
        if (esp_cache_msync(pendingNativeWrite + range.start, range.end - range.start,
                           ESP_CACHE_MSYNC_FLAG_DIR_C2M) != ESP_OK)
            return false;
        ++nextNativeRange;
    }
    pendingNativeWrite = nullptr;
    return true;
}

} // namespace

chipguy_JC8012P4A1C_display& panel() {
    return display;
}

void begin() {
    board.begin();
}

bool beginPanel(uint8_t rotation, bool allocateDrawBuffers) {
#if defined(TACTULA_P4_CACHE_SAFE_SCANOUT)
    // The Guition driver restarts its prebuilt DMA list at every frame boundary.
    // Check the linked SDK functions before starting a cache-safe interrupt.
    if (!esp_ptr_in_iram(reinterpret_cast<const void*>(dw_gdma_link_list_get_item)) ||
        !esp_ptr_in_iram(reinterpret_cast<const void*>(dw_gdma_channel_use_link_list)) ||
        !esp_ptr_in_iram(reinterpret_cast<const void*>(dw_gdma_channel_enable_ctrl)) ||
        !esp_ptr_in_iram(reinterpret_cast<const void*>(esp_timer_get_time))) {
        Serial.println("P4: cache-safe scanout functions are outside IRAM");
        return false;
    }
    Serial.println("P4: cache-safe scanout IRAM checks passed");
#endif
    // Guition flicker trial: reduce DPI bandwidth by 25%, retaining the
    // validated JD9365 porches. 60 MHz / (1002 * 1332) is about 44.96 Hz.
    constexpr uint32_t pixelClockHz = 60000000;
    display.setPanelTiming(JC8012PanelTiming{pixelClockHz, 20, 20, 162, 4, 10, 38});
    debugSerial.printf("Guition DSI: pixel clock=%u MHz, target refresh ~45 Hz\n",
                       (unsigned)(pixelClockHz / 1000000));
    if (!allocateDrawBuffers) display.setDrawBuffers(false);
    nextFramebuffer = 1;
    flipPending = false;
    lastPresented = nullptr;
    pendingNativeWrite = nullptr;
    firstFramePresented.store(false, std::memory_order_relaxed);
    if (!display.begin(rotation)) return false;
    // Match the Waveshare scanout QoS experiment; preserve write priorities
    // and leave PSRAM speed unchanged.
    constexpr uint32_t scanoutReadPriority = 15;
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0, AXI_ICM.mst_awqos_reg0.reg_gdma_mst1_awqos, scanoutReadPriority);
    axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1, AXI_ICM.mst_awqos_reg0.reg_gdma_mst2_awqos, scanoutReadPriority);
    debugSerial.printf("Guition DSI: AXI DW-GDMA read QoS M0=%u M1=%u\n",
                       (unsigned)AXI_ICM.mst_arqos_reg0.reg_gdma_mst1_arqos,
                       (unsigned)AXI_ICM.mst_arqos_reg0.reg_gdma_mst2_arqos);
    display.setBacklight(0);
    if (allocateDrawBuffers && armDmaBoot()) {
        if (testLiveReload()) {
            bootReloadPending = true;
            debugSerial.println("Deck: P4 boot live DMA reload active before splash");
        } else {
            const uint8_t fallback = retryAttempt ? DMA_LOCKED : DMA_RECOVERY;
            recoveryBoot = storeDmaBootMode(fallback) && fallback == DMA_RECOVERY;
            debugSerial.println("Deck: P4 boot reload refused; original driver retained");
        }
    }
    return true;
}

bool testStaticReload() {
    return display.testStaticReload();
}

bool testLiveReload() {
    if (!readyToDrawFrame() || !display.testLiveReload()) return false;
    liveReload.store(true, std::memory_order_release);
    return true;
}

bool liveReloadActive() {
    return liveReload.load(std::memory_order_acquire);
}

const char* dmaBootStatus() {
    switch (currentBootMode) {
        case DMA_AUTO: return liveReloadActive() ? "active" : "armed";
        case DMA_PENDING:
        case DMA_RETRY_PENDING: return liveReloadActive() ? "validating" : "armed";
        case DMA_RECOVERY: return "recovering";
        case DMA_RETRY_READY: return "armed";
        case DMA_LOCKED: return "locked";
        case DMA_DISABLED: return "disabled";
        default: return "unavailable";
    }
}

void confirmDmaBoot() {
    if (!bootReloadPending || !hasPresentedFrame()) return;
    if (storeDmaBootMode(DMA_AUTO)) {
        bootReloadPending = false;
        debugSerial.println("Deck: P4 boot live DMA validated (startup guard cleared)");
    }
}

// Called from the application loop only after a stable recovery boot and
// when no firmware or extension update is active. Never switch DMA live
// while the renderer is using it; the caller performs one normal restart.
bool rearmDmaRecovery() {
    if (!recoveryBoot || !hasPresentedFrame()) return false;
    if (!storeDmaBootMode(DMA_RETRY_READY)) return false;
    recoveryBoot = false;
    debugSerial.println("Deck: P4 recovery stable; automatic live DMA retry armed");
    return true;
}

bool setDmaBootEnabled(bool enabled) {
    if (!storeDmaBootMode(enabled ? DMA_AUTO : DMA_DISABLED)) return false;
    bootReloadPending = false;
    recoveryBoot = false;
    return true;
}

void enableRadio() {
    board.setRadioPower(true);
    delay(200);
}

void prepareBacklight() {
    driveBacklightLow();
    // Release the restart hold after configuring the new output to the same level.
    gpio_hold_dis(backlightPin);
}

void blankBacklightForRestart() {
    display.setBacklight(0);
    ledcDetach(backlightPin);
    driveBacklightLow();
    gpio_hold_en(backlightPin);
}

bool hasPresentedFrame() {
    return firstFramePresented.load(std::memory_order_acquire);
}

void setBacklight(uint8_t level) {
    display.setBacklight((int(level) * 100 + 127) / 255);
    ++backlightWrites;
}

BacklightStats backlightStats() {
    return {ledcRead(backlightPin), ledcReadFreq(backlightPin), backlightWrites};
}

const uint16_t* scanoutBuffer(unsigned index) {
    return index < 2 ? display.getFramebuffer(index) : nullptr;
}

uint16_t* drawBuffer() {
    return display.getDrawBuffer(0);
}

bool readyToDrawFrame() {
    // A timed-out PPA worker can still be reading the staging buffer.
    if (flipPending) {
        if (!display.waitFlipComplete(500)) return false;
        flipPending = false;
    }
    if (flushNativeWrite()) return true;
    delay(1);
    return false;
}

bool presentFrame() {
    // Also used immediately after a failed native update. Write back any CPU
    // changes before allowing DMA to replace that framebuffer.
    if (!flushNativeWrite()) return false;
    // The managed driver selects the buffer not in use by scanout.
    display.flip(0, nextFramebuffer);
    flipPending = true;
    bool presented = false;
    if (!display.waitFlipComplete(500, &presented)) return false;
    flipPending = false;
    if (!presented) return false;
    nextFramebuffer ^= 1;
    lastPresented = display.lastPresentedFramebuffer();
    firstFramePresented.store(true, std::memory_order_release);
    return true;
}

ScanoutTarget idleScanoutTarget() {
    if (liveReloadActive() || flipPending || pendingNativeWrite) return {nullptr, 0};
    const int index = display.idleFramebufferIndex();
    if (index < 0) return {nullptr, 0};
    return {display.getFramebuffer(index), static_cast<uint8_t>(index)};
}

bool presentNativeScanout(const ScanoutTarget& target, const NativeScanoutWrite& write) {
    if (liveReloadActive()) return false;
    pendingNativeWrite = reinterpret_cast<uint8_t*>(target.pixels);
    pendingNativeRanges = write;
    nextNativeRange = 0;
    if (!flushNativeWrite()) {
        Serial.println("P4: native scanout cache writeback failed");
        return false;
    }
    if (display.idleFramebufferIndex() != target.index) return false;
    display.setActiveFramebuffer(target.index, true);
    if (!display.isFramebufferScanning(target.index)) return false;
    lastPresented = target.pixels;
    nextFramebuffer = target.index ^ 1;
    return true;
}

const uint16_t* lastPresentedFramebuffer() {
    return lastPresented;
}

uint32_t scanoutFrames() {
    return display.getFrameCount();
}

uint32_t scanoutUnderruns() {
    return display.getUnderrunCount();
}

ScanoutTiming takeScanoutTiming() {
    ScanoutTiming timing{};
#if defined(TACTULA_P4_MANAGED_BACKLIGHT)
    tactula_p4_scanout_timing(&timing.worstGapUs, &timing.lateFrames, &timing.lastLateUs);
#endif
    return timing;
}

bool readTouch(TouchSample& sample) {
    return display.touchAvailable() &&
           display.getTouchDriver().getTouch(&sample.nativeX, &sample.nativeY, &sample.fingers) &&
           display.mapTouch(sample.nativeX, sample.nativeY, sample.x, sample.y);
}

} // namespace p4Board
