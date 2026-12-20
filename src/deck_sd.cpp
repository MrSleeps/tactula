#include "debug_log.h"
#include "deck_sd.h"
#include "deck_icon_storage.h"
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include "deck_wall.h"
#include "deck_config.h"
#include "tactula_settings.h"
#include "config.h"
#include <LittleFS.h>
#include <Preferences.h>
#include <vfs_api.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <driver/sdmmc_host.h>
#if defined(BOARD_IS_JC8012P4A1C)
#if defined(BOARD_IS_WAVESHARE_7B)
#include <esp32-hal-ldo.h>
// Waveshare 7B slot-0 wiring (vendor BSP / TouchDeck board profile).
namespace WaveshareSd {
constexpr int SD_CLK_PIN=43, SD_CMD_PIN=44, SD_D0_PIN=39, SD_D1_PIN=40,
              SD_D2_PIN=41, SD_D3_PIN=42, SD_LDO_CHAN=4;
}
#else
#include <JC8012P4A1C_Board.h>
#endif
#include <sd_pwr_ctrl.h>
#include <sd_pwr_ctrl_by_on_chip_ldo.h>
#endif
#include <driver/sdspi_host.h>
#include <driver/gpio.h>
#include <driver/spi_master.h>
#include <freertos/semphr.h>
#include <esp_log.h>
#include <esp_task_wdt.h>
#include <esp_heap_caps.h>
#include <diskio_impl.h>
#include <diskio_sdmmc.h>
#include <ff.h>
#include <ctype.h>
#include <algorithm>
#include <atomic>

#if defined(BOARD_IS_WAVESHARE_7B)
#define TACTULA_SD_BOARD WaveshareSd
#else
#define TACTULA_SD_BOARD JC8012P4A1C_Board
#endif

namespace deck {
namespace {

bool s_mounted = false;
sdmmc_card_t* s_card = nullptr;
bool s_storageFinished = false;
bool s_weatherAssetsMigrated = false;
bool s_legacySdRoot = false, s_legacyCustom = false;
const char* s_sdMigration = "";
std::atomic<bool> s_companionCache{false};
const char* s_error = "";  // why an enabled card is not mounted
const char* s_mode = "";   // bus the card mounted on
const char* s_sdmmcError = "";  // why SD mode failed before the SPI fallback
const char* s_format = "";      // result of a format requested before this boot
uint32_t s_indexMs = 0;
fs::FSImplPtr s_impl(new VFSImpl());
fs::FS s_fs(s_impl);
StaticSemaphore_t s_mutexBuffer;
SemaphoreHandle_t s_mutex = nullptr;
WallFiles s_index[2][2];
uint64_t s_protected[2][8];
WallVector<uint64_t> s_roles[2];
// 0 not read, 1 legacy without an index, 2 committed, 3 damaged (fail closed).
uint8_t s_roleState[2] = {};
uint32_t s_roleEpoch[2] = {};
constexpr uint32_t ROLE_MAGIC = 0x31524754;

struct Lock {
  Lock() { xSemaphoreTake(s_mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(s_mutex); }
};

String rolePath(bool p) { return String(wallDir(p, true)) + "/usage.idx"; }

bool readRoles(const String& path, WallVector<uint64_t>& result) {
  File f = wallFs().open(path, FILE_READ);
  if (!f || f.size() < sizeof(uint32_t)) return false;
  uint32_t magic = 0;
  if (f.read((uint8_t*)&magic, sizeof(magic)) != sizeof(magic) || magic != ROLE_MAGIC) return false;
  const size_t bytes = f.size() - sizeof(magic);
  if (bytes % sizeof(uint64_t) || bytes > heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 2) return false;
  WallVector<uint64_t> entries;
  if (bytes) {
    entries.resize(bytes / sizeof(uint64_t));
    if (f.read((uint8_t*)entries.data(), bytes) != bytes) return false;
  }
  for (size_t i = 0; i < entries.size(); ++i) {
    if (!(entries[i] & 3) || (entries[i] >> 2) > UINT32_MAX ||
        (i && (entries[i - 1] >> 2) >= (entries[i] >> 2))) return false;
  }
  result.swap(entries);
  return true;
}

void ensureRoles(bool p) {
  if (s_roleState[p]) return;
  const String path = rolePath(p);
  if (readRoles(path, s_roles[p]) || readRoles(path + ".bak", s_roles[p])) s_roleState[p] = 2;
  else s_roleState[p] = wallFs().exists(path) || wallFs().exists(path + ".bak") ? 3 : 1;
}

uint8_t usageLocked(bool p, uint32_t id) {
  ensureRoles(p);
  if (s_roleState[p] == 1) return 3;
  const uint64_t target = (uint64_t)id << 2;
  const auto it = std::lower_bound(s_roles[p].begin(), s_roles[p].end(), target);
  return it != s_roles[p].end() && (*it >> 2) == id ? *it & 3 : 0;
}

void sortFiles(WallFiles& files) {
  std::sort(files.begin(), files.end(), [](const WallFile& a, const WallFile& b) { return a.id < b.id; });
}

bool metadata(bool p, bool d, const String& name, WallFile& file) {
  const String path = String("/sd") + wallDir(p, d) + "/" + name;
  struct stat st;
  if (stat(path.c_str(), &st) || !S_ISREG(st.st_mode)) return false;
  file = {wallId(name) | (uint64_t)d << 32, (size_t)st.st_size, (uint32_t)st.st_mtime};
  return true;
}

void indexErase(bool p, bool d, uint64_t id) {
  auto& files = s_index[p][d];
  files.erase(std::remove_if(files.begin(), files.end(),
                            [id](const WallFile& f) { return f.id == id; }), files.end());
}

void indexChanged(bool p, bool d, const String& name) {
  indexErase(p, d, wallId(name) | (uint64_t)d << 32);
  WallFile file;
  if (metadata(p, d, name, file)) {
    s_index[p][d].push_back(file);
    sortFiles(s_index[p][d]);
  }
}

// A card left mid-transfer by a warm reset can miss the first init.
constexpr int SD_MOUNT_TRIES = 3;

// Slot wiring: CLK 12, CMD/MOSI 11, DAT0/MISO 13, DAT3/CS 10.
esp_vfs_fat_mount_config_t mountConfig() {
  esp_vfs_fat_mount_config_t mc = {};
  mc.format_if_mount_failed = false;
  mc.max_files = 8;  // brand icon sizes hold files open next to the gallery and portal ones
  mc.allocation_unit_size = 16 * 1024;
  return mc;
}

// 1-bit SD mode, set up as the vendor's SD_MMC.setPins(12, 11, 13) demo:
// DAT3 and the pull-ups are left to the board.
esp_err_t sdmmcConfig(sdmmc_host_t& host, sdmmc_slot_config_t& slot) {
  host = SDMMC_HOST_DEFAULT();
#if defined(BOARD_IS_JC8012P4A1C)
  // Slot 0 uses fixed IO_MUX pins on the P4. Keep slot 1 for the C6.
  host.slot = SDMMC_HOST_SLOT_0;
  host.flags = SDMMC_HOST_FLAG_4BIT | SDMMC_HOST_FLAG_DEINIT_ARG;
  host.deinit_p = sdmmc_host_deinit_slot;
  host.max_freq_khz = SDMMC_FREQ_DEFAULT;
  // Explicitly select the Guition slot-0 IO_MUX pins.
  slot = SDMMC_SLOT_CONFIG_DEFAULT();
  slot.width = 4;
  slot.clk = static_cast<gpio_num_t>(TACTULA_SD_BOARD::SD_CLK_PIN);
  slot.cmd = static_cast<gpio_num_t>(TACTULA_SD_BOARD::SD_CMD_PIN);
  slot.d0 = static_cast<gpio_num_t>(TACTULA_SD_BOARD::SD_D0_PIN);
  slot.d1 = static_cast<gpio_num_t>(TACTULA_SD_BOARD::SD_D1_PIN);
  slot.d2 = static_cast<gpio_num_t>(TACTULA_SD_BOARD::SD_D2_PIN);
  slot.d3 = static_cast<gpio_num_t>(TACTULA_SD_BOARD::SD_D3_PIN);
  slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
  slot.cd = SDMMC_SLOT_NO_CD;
  slot.wp = SDMMC_SLOT_NO_WP;
  static sd_pwr_ctrl_handle_t power = nullptr;
  if (!power) {
    sd_pwr_ctrl_ldo_config_t ldo = {};
    ldo.ldo_chan_id = TACTULA_SD_BOARD::SD_LDO_CHAN;
#if defined(BOARD_IS_WAVESHARE_7B)
    // Arduino 3.3.13 periman can already own VO4 for GPIOs 39-48.
    // Transfer ownership just as the upstream SD_MMC driver does.
    ldoSdmmcPrepareAcquire(ldo.ldo_chan_id);
#endif
    esp_err_t err = sd_pwr_ctrl_new_on_chip_ldo(&ldo, &power);
    if (err != ESP_OK) {
#if defined(BOARD_IS_WAVESHARE_7B)
      ldoSdmmcDriverCreateFailed(ldo.ldo_chan_id);
#endif
      debugSerial.printf("Deck: SD LDO4 acquire failed: %s\n", esp_err_to_name(err));
      return err;
    }
#if defined(BOARD_IS_WAVESHARE_7B)
    ldoSdmmcDriverAttached(ldo.ldo_chan_id);
#endif
    // The rail supplies both the card and its pull-ups. Give it time
    // to settle before the host sends identification commands.
    err = sd_pwr_ctrl_set_io_voltage(power, 3300);
    if (err != ESP_OK) {
      debugSerial.printf("Deck: SD LDO4 voltage setup failed: %s\n", esp_err_to_name(err));
      sd_pwr_ctrl_del_on_chip_ldo(power);
      power = nullptr;
#if defined(BOARD_IS_WAVESHARE_7B)
      ldoSdmmcDriverDetached(ldo.ldo_chan_id);
#endif
      return err;
    }
    delay(100);
    debugSerial.println("Deck: SD slot 0 LDO4 set to 3.3 V");
  }
  host.pwr_ctrl_handle = power;
#if defined(BOARD_IS_WAVESHARE_7B)
  // Enable card power only after SDMMC owns the 3.3 V IO rail.
  pinMode(45, OUTPUT);
  digitalWrite(45, LOW); // active-low card power
  delay(100);
#endif
#else
  host.flags = SDMMC_HOST_FLAG_1BIT;
  host.max_freq_khz = SDMMC_FREQ_DEFAULT;
  slot = SDMMC_SLOT_CONFIG_DEFAULT();
  slot.width = 1;
  slot.clk = GPIO_NUM_12;
  slot.cmd = GPIO_NUM_11;
  slot.d0 = GPIO_NUM_13;
  // S3 defaults put D2/D3 on GPIO 12/13, this slot's CLK and D0.
  slot.d1 = slot.d2 = slot.d3 = GPIO_NUM_NC;
  slot.d4 = slot.d5 = slot.d6 = slot.d7 = GPIO_NUM_NC;
#endif
  return ESP_OK;
}

esp_err_t mountSdmmc(sdmmc_card_t** card) {
  sdmmc_host_t host;
  sdmmc_slot_config_t slot;
  const esp_err_t config = sdmmcConfig(host, slot);
  if (config != ESP_OK) return config;
  const esp_vfs_fat_mount_config_t mc = mountConfig();
  return esp_vfs_fat_sdmmc_mount("/sd", &host, &slot, &mc, card);
}

esp_err_t mountSpi(sdmmc_card_t** card) {
#if defined(BOARD_IS_WAVESHARE_7B)
  // Dedicated native SDMMC slot; do not drive it via SPI fallback.
  return ESP_ERR_NOT_SUPPORTED;
#endif
  spi_bus_config_t bus = {};
#if defined(BOARD_IS_JC8012P4A1C)
  sdmmc_host_t nativeHost;
  sdmmc_slot_config_t nativeSlot;
  const esp_err_t power = sdmmcConfig(nativeHost, nativeSlot);
  if (power != ESP_OK) return power;
  // Guition's demo drives the same slot over SPI using these four signals.
  bus.mosi_io_num = TACTULA_SD_BOARD::SD_CMD_PIN;
  bus.miso_io_num = TACTULA_SD_BOARD::SD_D0_PIN;
  bus.sclk_io_num = TACTULA_SD_BOARD::SD_CLK_PIN;
  constexpr gpio_num_t cs = static_cast<gpio_num_t>(TACTULA_SD_BOARD::SD_D3_PIN);
  constexpr int clockKHz = 10000;
#else
  bus.mosi_io_num = 11;
  bus.miso_io_num = 13;
  bus.sclk_io_num = 12;
  constexpr gpio_num_t cs = GPIO_NUM_10;
  constexpr int clockKHz = 20000;
#endif
  bus.quadwp_io_num = bus.quadhd_io_num = -1;
  bus.max_transfer_sz = 4096;
  esp_err_t err = spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO);
  if (err != ESP_OK) return err;
  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SPI3_HOST;
  host.max_freq_khz = clockKHz;
  sdspi_device_config_t dev = SDSPI_DEVICE_CONFIG_DEFAULT();
  dev.gpio_cs = cs;
  dev.host_id = SPI3_HOST;
  const esp_vfs_fat_mount_config_t mc = mountConfig();
  err = esp_vfs_fat_sdspi_mount("/sd", &host, &dev, &mc, card);
  if (err != ESP_OK) spi_bus_free(SPI3_HOST);
  return err;
}

// Driver error lines logged while mounting, for the portal (#2).
char* s_log = nullptr;
size_t s_logLen = 0;
constexpr size_t SD_LOG_SIZE = 1024;
size_t s_logSection = 0;  // dedupe only within the current "SD mode:" / "SPI:" block
portMUX_TYPE s_logMux = portMUX_INITIALIZER_UNLOCKED;
vprintf_like_t s_prevLog = nullptr;

void logLine(const char* text, bool section = false) {
  const size_t len = strlen(text);
  portENTER_CRITICAL(&s_logMux);
  if (section) s_logSection = s_logLen;
  if ((section || !strstr(s_log + s_logSection, text)) && s_logLen + len + 2 < SD_LOG_SIZE) {
    memcpy(s_log + s_logLen, text, len);
    s_logLen += len;
    s_log[s_logLen++] = '\n';
    s_log[s_logLen] = 0;
  }
  portEXIT_CRITICAL(&s_logMux);
}

// Keeps each distinct line once, without the "E (352) " prefix.
int captureLog(const char* fmt, va_list args) {
  char line[160];
  va_list copy;
  va_copy(copy, args);
  int n = vsnprintf(line, sizeof(line), fmt, copy);
  va_end(copy);
  n = std::min<int>(n, sizeof(line) - 1);
  while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) n--;
  line[std::max(n, 0)] = 0;
  const char* text = strstr(line, ") ");
  text = text && text - line < 16 ? text + 2 : line;
  if (*text && (strstr(text, "sdmmc") || strstr(text, "sdspi") || strstr(text, "vfs_fat"))) logLine(text);
  return s_prevLog ? s_prevLog(fmt, args) : vprintf(fmt, args);
}

void logBegin() {
  if (!s_log) s_log = (char*)heap_caps_calloc(1, SD_LOG_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (s_log) s_prevLog = esp_log_set_vprintf(captureLog);
}

void logEnd() {
  if (s_log) esp_log_set_vprintf(s_prevLog);
}

void logf(const char* fmt, ...) {
  if (!s_log) return;
  char line[160];
  va_list args;
  va_start(args, fmt);
  vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);
  logLine(line);
  debugSerial.printf("Deck: SD %s\n", line);
}

// The card in SD mode with FatFs but without the VFS, for the probe and
// the format.
struct RawCard {
  sdmmc_card_t card = {};
  BYTE pdrv = 0xFF;
  bool host = false;
#if defined(BOARD_IS_JC8012P4A1C)
  bool slotReady = false;
#endif
  char drv[3] = {0};

  esp_err_t open() {
    sdmmc_host_t h;
    sdmmc_slot_config_t slot;
    esp_err_t err = sdmmcConfig(h, slot);
    if (err != ESP_OK) return err;
    err = h.init();
    if (err != ESP_OK) return err;
    host = true;
    if ((err = sdmmc_host_init_slot(h.slot, &slot)) != ESP_OK) return err;
#if defined(BOARD_IS_JC8012P4A1C)
    slotReady = true;
#endif
    if ((err = sdmmc_card_init(&h, &card)) != ESP_OK) return err;
    if ((err = ff_diskio_get_drive(&pdrv)) != ESP_OK) return err;
    ff_diskio_register_sdmmc(pdrv, &card);
    drv[0] = '0' + pdrv;
    drv[1] = ':';
    return ESP_OK;
  }
  ~RawCard() {
    if (pdrv != 0xFF) ff_diskio_unregister(pdrv);
#if defined(BOARD_IS_JC8012P4A1C)
    // This boot-time path runs before the C6 is started.
    if (slotReady) sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);
    else if (host) sdmmc_host_deinit();
#else
    if (host) sdmmc_host_deinit();
#endif
  }
};

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
uint16_t le16(const uint8_t* p) { return p[0] | p[1] << 8; }

// Why FatFs refused a card that answers: partition table, boot sector
// fields and the f_mount result (#2).
void probeCard() {
  logLine("Probe:", true);
  RawCard* rc = new RawCard();
  uint8_t* buf = (uint8_t*)heap_caps_malloc(512, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  FATFS* fs = (FATFS*)heap_caps_calloc(1, sizeof(FATFS), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  esp_err_t err = buf && fs ? rc->open() : ESP_ERR_NO_MEM;
  if (err != ESP_OK) {
    logf("card open %s", esp_err_to_name(err));
  } else if ((err = sdmmc_read_sectors(&rc->card, buf, 0, 1)) != ESP_OK) {
    logf("read sector 0 %s", esp_err_to_name(err));
  } else {
    logf("card %llu sectors of %u B", (unsigned long long)rc->card.csd.capacity,
         (unsigned)rc->card.csd.sector_size);
    uint32_t vbr = 0;
    if (buf[0] == 0xEB || buf[0] == 0xE9 || buf[0] == 0xE8) {
      logf("sector 0: boot sector, no partition table");
    } else {
      logf("sector 0: signature %04X", le16(buf + 510));
      for (int i = 0; i < 4; i++) {
        const uint8_t* e = buf + 446 + 16 * i;
        if (!e[4]) continue;
        logf("partition %d: status %02X type %02X start %u size %u", i + 1, e[0], e[4],
             (unsigned)le32(e + 8), (unsigned)le32(e + 12));
        if (!vbr) vbr = le32(e + 8);
      }
    }
    if (vbr && (err = sdmmc_read_sectors(&rc->card, buf, vbr, 1)) != ESP_OK) {
      logf("read sector %u %s", (unsigned)vbr, esp_err_to_name(err));
    } else if (vbr || buf[0] == 0xEB || buf[0] == 0xE9 || buf[0] == 0xE8) {
      char oem[9] = {0}, type16[9] = {0}, type32[9] = {0};
      for (int i = 0; i < 8; i++) {
        oem[i] = isprint(buf[3 + i]) ? buf[3 + i] : '.';
        type16[i] = isprint(buf[54 + i]) ? buf[54 + i] : '.';
        type32[i] = isprint(buf[82 + i]) ? buf[82 + i] : '.';
      }
      logf("boot: jump %02X OEM '%s' bytes/sec %u sec/clus %u reserved %u FATs %u", buf[0], oem,
           le16(buf + 11), buf[13], le16(buf + 14), buf[16]);
      logf("boot: root %u total16 %u total32 %u FAT16 size %u FAT32 size %u", le16(buf + 17),
           le16(buf + 19), (unsigned)le32(buf + 32), le16(buf + 22), (unsigned)le32(buf + 36));
      logf("boot: type '%s' / '%s' signature %04X", type16, type32, le16(buf + 510));
    }
    logf("f_mount result %d", (int)f_mount(fs, rc->drv, 1));
    f_mount(nullptr, rc->drv, 0);
  }
  delete rc;
  free(buf);
  free(fs);
}

// One FAT partition over the whole card, as esp_vfs_fat formats it.
const char* formatCard() {
  static char result[48];
  logLine("Format:", true);
  RawCard* rc = new RawCard();
  void* work = heap_caps_malloc(FF_MAX_SS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  esp_err_t err = work ? rc->open() : ESP_ERR_NO_MEM;
  if (err != ESP_OK) {
    snprintf(result, sizeof(result), "card open %s", esp_err_to_name(err));
  } else {
    const LBA_t parts[] = {100, 0, 0, 0};
    FRESULT res = f_fdisk(rc->pdrv, parts, work);
    if (res != FR_OK) {
      snprintf(result, sizeof(result), "f_fdisk %d", (int)res);
    } else {
      const MKFS_PARM opt = {FM_ANY, 2, 0, 0, 16 * 1024};
      res = f_mkfs(rc->drv, &opt, work, FF_MAX_SS);
      if (res != FR_OK) snprintf(result, sizeof(result), "f_mkfs %d", (int)res);
      else strlcpy(result, "OK", sizeof(result));
    }
  }
  logf("%s", result);
  delete rc;
  free(work);
  return result;
}

// All SD mode tries first: once SPI has addressed the card, SD mode times
// out until a power cycle, so interleaving hid the real error.
sdmmc_card_t* mountCard() {
  static char error[96];
  sdmmc_card_t* card = nullptr;
  esp_err_t mmcErr = ESP_OK;
  esp_err_t spiErr = ESP_OK;
  if (s_log) logLine("SD mode:", true);
  for (int i = 0; i < SD_MOUNT_TRIES && !card; i++) {
    if (i) delay(250);
    const esp_err_t err = mountSdmmc(&card);
    if (err != ESP_OK && mmcErr == ESP_OK) mmcErr = err;
  }
  const bool sdMode = card;
  if (sdMode) {
#if defined(BOARD_IS_JC8012P4A1C)
    s_mode = "SD 4-bit";
#else
    s_mode = "SD 1-bit";
#endif
  } else if (mmcErr == ESP_FAIL) {
    // The card answered but FatFs refused it; SPI cannot help a card
    // already in SD mode.
    if (s_log) probeCard();
  } else {
    if (s_log) logLine("SPI:", true);
    for (int i = 0; i < SD_MOUNT_TRIES && !card; i++) {
      if (i) delay(250);
      const esp_err_t err = mountSpi(&card);
      if (err != ESP_OK && spiErr == ESP_OK) spiErr = err;
    }
    if (card) s_mode = "SPI";
  }
  s_sdmmcError = sdMode ? "" : esp_err_to_name(mmcErr);
  if (!card && mmcErr == ESP_FAIL) {
    snprintf(error, sizeof(error), "SD %s: file system not accepted", esp_err_to_name(mmcErr));
    s_error = error;
    debugSerial.printf("Deck: SD mount failed: %s\n", s_error);
    return nullptr;
  }
  if (!card) {
    snprintf(error, sizeof(error), "SD %s, SPI %s", esp_err_to_name(mmcErr), esp_err_to_name(spiErr));
    s_error = error;
    debugSerial.printf("Deck: SD mount failed: %s\n", s_error);
    return nullptr;
  }
  s_error = "";
  debugSerial.printf("Deck: SD card %s, %s, %llu MB\n", card->cid.name, s_mode,
                (unsigned long long)card->csd.capacity * card->csd.sector_size / 1048576);
  return card;
}

// The earlier beta could create a new root containing only the weather pack.
// Check that exact shape before attempting to consolidate both roots.
bool sdContainsOnlyDirectory(const char* path, const char* allowed) {
  const String folder = String("/sd") + path;
  DIR* dir = opendir(folder.c_str());
  if (!dir) return false;
  bool ok = true;
  while (true) {
    errno = 0;
    const auto* entry = readdir(dir);
    if (!entry) { if (errno) ok = false; break; }
    if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
    if (strcmp(entry->d_name, allowed)) { ok = false; break; }
    if (entry->d_type == DT_UNKNOWN) {
      struct stat info {};
      if (stat((folder + "/" + entry->d_name).c_str(), &info) || !S_ISDIR(info.st_mode)) {
        ok = false; break;
      }
    } else if (entry->d_type != DT_DIR) { ok = false; break; }
  }
  closedir(dir);
  return ok;
}

// Run before the display starts using SD assets. Rename only regular files
// matching the reserved weather pack names, never overwrite a destination.
// The marker is written only after a complete scan and successful moves.
void migrateWeatherAssets(const bootmigration::Progress* progress = nullptr) {
  const String marker = String(sdLayout().weather) + "/.layout-v1";
  if (s_fs.exists(marker)) { s_weatherAssetsMigrated = true; return; }
  if ((!s_fs.exists(sdLayout().icons) && !s_fs.mkdir(sdLayout().icons)) ||
      (!s_fs.exists(sdLayout().weather) && !s_fs.mkdir(sdLayout().weather))) return;
  if (progress) progress->update("Checking weather assets...");
  const String folder = String("/sd") + sdCustomIconDir();
  DIR* dir = opendir(folder.c_str());
  if (!dir && errno != ENOENT) return;
  // Collect names before renaming; FAT directory iteration may be disturbed
  // by changing entries while the directory cursor is open.
  std::vector<String> names;
  bool ok = true;
  const bool watched = esp_task_wdt_status(nullptr) == ESP_OK;
  if (dir) {
    while (true) {
      errno = 0;
      const auto* entry = readdir(dir);
      if (!entry) { if (errno) ok = false; break; }
      if (watched) esp_task_wdt_reset();
      if (!weatherAssetName(entry->d_name)) continue;
      if (entry->d_type == DT_UNKNOWN) {
        struct stat info {};
        if (stat((folder + "/" + entry->d_name).c_str(), &info) != 0) { ok = false; continue; }
        if (!S_ISREG(info.st_mode)) continue;
      } else if (entry->d_type != DT_REG) continue;
      if (names.size() >= 512) { ok = false; break; }
      names.emplace_back(entry->d_name);
    }
    closedir(dir);
  }
  unsigned moved = 0, processed = 0;
  if (progress) progress->update("Organising weather assets...", 0, names.size());
  for (const String& name : names) {
    const String oldPath = String(sdCustomIconDir()) + "/" + name;
    const String newPath = iconStoragePath(name);
    if (watched) esp_task_wdt_reset();
    // Destination already present: keep both files, never overwrite.
    if (!s_fs.exists(newPath)) {
      if (s_fs.rename(oldPath, newPath) && s_fs.exists(newPath) && !s_fs.exists(oldPath)) ++moved;
      else ok = false;
    }
    ++processed;
    if (progress) progress->update("Organising weather assets...", processed, names.size());
    delay(1);
  }
  if (ok) {
    File file = s_fs.open(marker, "w");
    if (file) {
      file.close();
      s_weatherAssetsMigrated = s_fs.exists(marker);
    }
  }
  debugSerial.printf("Deck: weather asset migration moved=%u complete=%d\n", moved, s_weatherAssetsMigrated);
}

bool sdLayoutMigrationNeeded() {
  if (s_fs.exists(kTouchdeckSd.root) || s_fs.exists(kTactulaSd.legacyCustom)) return true;
  // Existing custom art without the weather completion marker needs a scan.
  // A blank card is ordinary initialisation, not a migration.
  return s_fs.exists(kTactulaSd.custom) &&
         !s_fs.exists(String(kTactulaSd.weather) + "/.layout-v1");
}

void chooseSdLayout() {
  s_legacySdRoot = s_fs.exists(kTouchdeckSd.root);
  s_legacyCustom = s_fs.exists(sdLayout().legacyCustom) ||
      (s_legacySdRoot && !s_fs.exists(sdLayout().custom));
}

bool applySdLayoutMigration(const bootmigration::Progress& progress) {
  // Invalidate any earlier weather completion marker before moving a legacy
  // directory. Otherwise an interruption immediately after a root/custom
  // rename could cause the next boot to miss newly arrived weather files.
  if (s_fs.exists(kTouchdeckSd.root) || s_fs.exists(kTactulaSd.legacyCustom)) {
    const SdLayout* layouts[] = {&kTouchdeckSd, &kTactulaSd};
    for (const auto* layout : layouts) {
      const String marker = String(layout->weather) + "/.layout-v1";
      if (s_fs.exists(marker) && (!s_fs.remove(marker) || s_fs.exists(marker))) {
        s_sdMigration = "SD migration could not reset its weather completion marker";
        return false;
      }
    }
  }
  progress.update("Migrating storage directories...", 0, 3);
  const bool rootReady = migrateSdRoot(s_fs, sdContainsOnlyDirectory);
  chooseSdLayout();
  if (!rootReady || s_legacySdRoot || !s_fs.exists(kTactulaSd.root)) {
    s_sdMigration = "Legacy SD root retained; migration blocked by a conflict or filesystem error";
    return false;
  }
  progress.update("Organising custom icons...", 1, 3);
  const bool customReady = migrateCustomIcons(s_fs, sdLayout());
  chooseSdLayout();
  if (!customReady || s_legacyCustom) {
    s_sdMigration = "Legacy custom icon folder retained; migration blocked by a conflict or filesystem error";
    return false;
  }
  // Derived cache only: safe to rebuild if its old name cannot be changed.
  const String prior = String(sdLayout().root) + "/.bedroom-icons.json";
  if (s_fs.exists(prior) && !s_fs.exists(sdLayout().iconIndex))
    s_fs.rename(prior, sdLayout().iconIndex);
  progress.update("Checking weather assets...", 2, 3);
  migrateWeatherAssets(&progress);
  if (!s_weatherAssetsMigrated) {
    s_sdMigration = "Weather asset migration incomplete; retained legacy files";
    return false;
  }
  return true;
}

bool verifySdLayoutMigration() {
  return !s_fs.exists(kTouchdeckSd.root) && s_fs.exists(kTactulaSd.root) &&
         !s_fs.exists(kTactulaSd.legacyCustom) &&
         s_weatherAssetsMigrated &&
         s_fs.exists(String(kTactulaSd.weather) + "/.layout-v1");
}

// Add additional SD migrations here in dependency order; other storage
// owners can use the same runner after their respective mounts.
const bootmigration::Task s_sdMigrations[] = {
  {"sd-layout-v1", "Migrating storage", sdLayoutMigrationNeeded,
   applySdLayoutMigration, verifySdLayoutMigration, nullptr}
};

}  // namespace

bool wallOnSd() { return s_mounted; }
bool weatherAssetsMigrated() { return s_weatherAssetsMigrated && !s_legacySdRoot && !s_legacyCustom; }
const SdLayout& sdLayout() { return s_legacySdRoot ? kTouchdeckSd : kTactulaSd; }
const char* sdCustomIconDir() { return s_legacyCustom ? sdLayout().legacyCustom : sdLayout().custom; }
const char* sdMigrationStatus() { return s_sdMigration; }
const char* wallSdError() { return s_error; }
const char* wallSdMode() { return s_mode; }
const char* wallSdmmcError() { return s_sdmmcError; }
const char* wallSdLog() { return s_log ? s_log : ""; }
const char* wallSdFormatResult() { return s_format; }

bool wallSdFormatRequest() {
  Preferences prefs;
  if (!prefs.begin(NVS_NAMESPACE, false)) return false;
  const bool ok = prefs.putBool("sdfmt", true);
  prefs.end();
  return ok;
}
uint32_t wallIndexMs() { return s_indexMs; }
fs::FS& wallFs() {
  if (s_mounted) return s_fs;
  deckFsReady();
  return LittleFS;
}
const char* wallRoot() { return s_mounted ? sdLayout().wall : "/wall"; }
const char* wallTemp(bool daily) {
  return s_mounted ? (daily ? sdLayout().wallDailyUpload : sdLayout().wallUpload)
                   : (daily ? "/wall/daily.up" : "/wall.up");
}

const char* wallDir(bool portrait, bool daily) {
  if (daily && s_companionCache.load())
    return s_mounted ? sdLayout().wallCompanion[portrait]
                     : (portrait ? "/wall/cp" : "/wall/cl");
  if (s_mounted)
    return daily ? sdLayout().wallDaily[portrait] : sdLayout().wallOwn[portrait];
  return daily ? (portrait ? "/wall/dp" : "/wall/dl") : (portrait ? "/wall/p" : "/wall/l");
}

uint64_t wallFreeBytes() {
  if (!s_mounted) return deckFsReady() ? LittleFS.totalBytes() - LittleFS.usedBytes() : 0;
  uint64_t total = 0, free = 0;
  return esp_vfs_fat_info("/sd", &total, &free) == ESP_OK ? free : 0;
}

uint64_t wallTotalBytes() {
  if (!s_mounted) return deckFsReady() ? LittleFS.totalBytes() : 0;
  uint64_t total = 0, free = 0;
  return esp_vfs_fat_info("/sd", &total, &free) == ESP_OK ? total : 0;
}

void wallStorageBegin() {
  s_companionCache.store(dispSettings.wallSource == WALL_SOURCE_FEED);
  s_mutex = xSemaphoreCreateMutexStatic(&s_mutexBuffer);
  for (auto& orientation : s_protected)
    for (auto& id : orientation) id = UINT64_MAX;
  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, true)) {
    const char* keys[2][3] = {{"wpin_l", s_companionCache.load() ? "wpin_cl" : "wpin_dl", "wpin_bl"}, {"wpin_p", s_companionCache.load() ? "wpin_cp" : "wpin_dp", "wpin_bp"}};
    for (int p = 0; p < 2; p++)
      for (int source = 0; source < 3; source++) {
        const char* key = keys[p][source];
        if (!prefs.isKey(key)) continue;
        String name = prefs.getString(key, "");
        if (source == 1 && wallValidName(name)) name = "d/" + name;
        if (wallValidRef(name)) s_protected[p][4 + source] = wallId(name);
      }
    prefs.end();
  }
  if (!dispSettings.sdCard) return;
  bool format = false;
  if (prefs.begin(NVS_NAMESPACE, false)) {
    format = prefs.getBool("sdfmt", false);
    if (format) prefs.remove("sdfmt");  // cleared first: a crash must not format again
    prefs.end();
  }
  logBegin();
  if (format) s_format = formatCard();
  sdmmc_card_t* card = mountCard();
  logEnd();
  if (!card) return;
  s_impl->mountpoint("/sd");
  s_mounted = true;
  s_card = card;
  // No migration or asset indexing until the panel is ready. Preserve the
  // old path selection in the interim, including on the headless fallback.
  chooseSdLayout();
}

void wallStorageFinish(bootmigration::Observer observer) {
  if (!s_mounted || s_storageFinished) return;
  s_storageFinished = true;
  const auto result = bootmigration::runGuarded(s_sdMigrations,
      sizeof(s_sdMigrations) / sizeof(s_sdMigrations[0]), observer);
  if (result == bootmigration::Outcome::Deferred)
    s_sdMigration = "SD migration deferred after a panic or watchdog reset; restart when ready to retry";
  if (result == bootmigration::Outcome::Failed && !*s_sdMigration)
    s_sdMigration = "SD migration verification incomplete; retained available files";
  if (*s_sdMigration) debugSerial.printf("Deck: %s\n", s_sdMigration);
  debugSerial.printf("Deck: SD root=%s custom=%s\n", sdLayout().root, sdCustomIconDir());
  bool ok = (s_fs.exists(sdLayout().root) || s_fs.mkdir(sdLayout().root)) &&
            (s_fs.exists(wallRoot()) || s_fs.mkdir(wallRoot()));
  for (int p = 0; p < 2; p++)
    for (int d = 0; d < 2; d++) ok &= s_fs.exists(wallDir(p, d)) || s_fs.mkdir(wallDir(p, d));
  if (!ok) {
    s_error = "gallery folders unavailable";
    debugSerial.println("Deck: SD gallery directories unavailable");
    s_mounted = false;
    s_impl->mountpoint(nullptr);
    esp_vfs_fat_sdcard_unmount("/sd", s_card);
    s_card = nullptr;
    if (!strcmp(s_mode, "SPI")) spi_bus_free(SPI3_HOST);
    s_mode = "";
    return;
  }
  // Blank cards or already migrated cards initialise/read the marker
  // quietly. Do not retry a failed migration within this same boot.
  if (result == bootmigration::Outcome::None) migrateWeatherAssets();
  if (!s_weatherAssetsMigrated && !*s_sdMigration)
    s_sdMigration = "Weather asset migration incomplete; retained legacy files";
  wallRebuildIndex();
  debugSerial.println("Deck: SD galleries mounted");
}

void wallUseCompanionCache(bool enabled) {
  if (s_companionCache.exchange(enabled) == enabled) return;
  if (wallOnSd() || deckFsReady()) {
    wallFs().mkdir(wallRoot());
    for (int p = 0; p < 2; ++p) wallFs().mkdir(wallDir(p, true));
  }
  wallRebuildIndex();
}

void wallRebuildIndex() {
  if (!s_mounted) return;
  Lock lock;
  const uint32_t start = millis();
  for (int p = 0; p < 2; p++) {
    for (int d = 0; d < 2; d++) {
      WallFiles files;
      const String path = String("/sd") + wallDir(p, d);
      DIR* dir = opendir(path.c_str());
      if (!dir) { s_index[p][d].clear(); continue; }
      while (struct dirent* entry = readdir(dir)) {
        if (!wallValidName(entry->d_name)) continue;
        WallFile file;
        if (metadata(p, d, entry->d_name, file)) files.push_back(file);
      }
      closedir(dir);
      sortFiles(files);
      s_index[p][d].swap(files);
    }
  }
  s_indexMs = millis() - start;
}

WallFiles wallListDir(const char* path) {
  if (s_mounted) {
    Lock lock;
    for (int p = 0; p < 2; p++)
      for (int d = 0; d < 2; d++)
        if (!strcmp(path, wallDir(p, d))) return s_index[p][d];
    return {};
  }
  WallFiles files;
  if (!deckFsReady()) return files;
  File dir = LittleFS.open(path);
  if (!dir || !dir.isDirectory()) return files;
  for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
    String name = f.name();
    name = name.substring(name.lastIndexOf('/') + 1);
    if (!f.isDirectory() && wallValidName(name))
      files.push_back({wallId(name), f.size(), (uint32_t)f.getLastWrite()});
  }
  sortFiles(files);
  return files;
}

uint8_t wallCompanionUsage(bool p, uint32_t id) {
  if (!s_mounted || !s_companionCache.load()) return 3;
  Lock lock;
  return usageLocked(p, id);
}

bool wallSeparateFrame(bool p) {
  if (!s_mounted || !s_companionCache.load()) return false;
  Lock lock;
  ensureRoles(p);
  return s_roleState[p] == 3 || std::any_of(s_roles[p].begin(), s_roles[p].end(),
    [](uint64_t entry) { return (entry & 3) != 3; });
}

uint32_t wallCompanionRoleEpoch(bool p) {
  if (!s_mounted || !s_companionCache.load()) return 0;
  Lock lock;
  return s_roleEpoch[p];
}

WallFiles wallCompanionFiles(bool p, uint8_t usage) {
  Lock lock;
  WallFiles files;
  for (auto f : s_index[p][1]) {
    if (!(usageLocked(p, (uint32_t)f.id) & usage)) continue;
    f.id = (uint32_t)f.id;
    files.push_back(f);
  }
  return files;
}

bool wallCommitCompanionRoles(bool p, WallVector<uint64_t>& roles) {
  if (!s_mounted || !s_companionCache.load()) return false;
  std::sort(roles.begin(), roles.end());
  Lock lock;
  ensureRoles(p);
  if (s_roleState[p] == 2 && s_roles[p] == roles) return true;
  const String path = rolePath(p), tmp = path + ".tmp", bak = path + ".bak";
  wallFs().remove(tmp);
  File f = wallFs().open(tmp, FILE_WRITE);
  const size_t bytes = roles.size() * sizeof(uint64_t);
  bool ok = f && f.write((const uint8_t*)&ROLE_MAGIC, sizeof(ROLE_MAGIC)) == sizeof(ROLE_MAGIC) &&
      (!bytes || f.write((const uint8_t*)roles.data(), bytes) == bytes);
  if (f) { f.flush(); f.close(); }
  WallVector<uint64_t> verify;
  ok = ok && readRoles(tmp, verify) && verify == roles;
  if (!ok) { wallFs().remove(tmp); return false; }
  if (wallFs().exists(path)) {
    // Keep the previous valid index recoverable if power fails during the rename.
    // When recovery used the backup, don't replace that valid backup with a damaged file.
    WallVector<uint64_t> old;
    if (readRoles(path, old)) {
      wallFs().remove(bak);
      if (!wallFs().rename(path, bak)) { wallFs().remove(tmp); return false; }
    } else if (!wallFs().remove(path)) { wallFs().remove(tmp); return false; }
  }
  if (!wallFs().rename(tmp, path)) {
    if (wallFs().exists(bak)) wallFs().rename(bak, path);
    wallFs().remove(tmp);
    return false;
  }
  wallFs().remove(bak);
  s_roles[p].swap(roles);
  s_roleState[p] = 2;
  ++s_roleEpoch[p];
  return true;
}

void wallIndexChanged(bool p, bool d, const String& name) {
  if (!s_mounted) return;
  Lock lock;
  indexChanged(p, d, name);
}

void wallProtect(bool p, int slot, const String& name) {
  Lock lock;
  s_protected[p][slot] = wallValidRef(name) ? wallId(name) : UINT64_MAX;
}

bool wallRemoveFile(bool p, bool d, const String& name, bool protect) {
  Lock lock;
  const uint64_t id = wallId(name) | (uint64_t)d << 32;
  if (protect)
    for (uint64_t kept : s_protected[p]) if (kept == id) return false;
  const String path = String(wallDir(p, d)) + "/" + name;
  // Each FAT lookup scans the directory: skip the stat a re-index would do.
  if (!wallFs().remove(path)) return false;
  if (s_mounted) indexErase(p, d, id);
  return true;
}

}  // namespace deck
