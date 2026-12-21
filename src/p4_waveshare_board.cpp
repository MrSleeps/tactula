// Waveshare 7B backend, independent of Guition board driver.
#include "p4_board.h"
#include "deck_panel.h"
#include <Arduino.h>
#include <Wire.h>
#include <esp_lcd_mipi_dsi.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_ldo_regulator.h>
#include <esp_cache.h>
#include <esp_heap_caps.h>
#include <atomic>
#include <algorithm>
#include <cstring>
#include <esp_attr.h>
#include <sdkconfig.h>
#if !CONFIG_SPIRAM_SPEED_250M || CONFIG_SPIRAM_SPEED != 250
#error "Waveshare PSRAM trial requires an SDK actually configured for 250 MHz"
#endif
#if !CONFIG_LCD_DSI_ISR_CACHE_SAFE || !CONFIG_DW_GDMA_ISR_IRAM_SAFE
#error "Waveshare PSRAM trial requires cache-safe DSI and GDMA"
#endif
#include <esp_timer.h>
#include <esp_memory_utils.h>
#include <esp_private/dw_gdma.h>
#include <hal/dw_gdma_ll.h>
#include <hal/mipi_dsi_brg_ll.h>
#include <esp_intr_alloc.h>
#include <esp_system.h>
#include <esp_app_desc.h>
#include <cstdlib>
#include <Preferences.h>
#include "waveshare_dma_recovery.h"
#include <hal/axi_icm_ll.h>
#include <esp32p4/rom/cache.h>
#include <soc/cache_reg.h>
#include <soc/soc.h>
#include "debug_log.h"
#include <driver/gpio.h>
#include <driver/usb_serial_jtag.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
// The exact Arduino 3.3.13 IDF DPI source (a45de8cc) allocates one
// MEM -> DSI channel and restarts its single-descriptor list on completion.
// Linker wrappers select reload only for that channel during panel creation.
// No opaque SDK structure casts, channel scanning or live mode switching.
namespace {
bool creatingDpi=false, reloadRequested=false, initializingDpi=false, reloadConfigured=false;
// The upstream DPI allocator guarantees cache-line alignment, which can be
// 64 bytes on Waveshare. Our reload copy path deliberately requires 128.
constexpr size_t reloadAlignment=128;
constexpr uint32_t dpiFrameCaps=MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT | MALLOC_CAP_DMA;
DRAM_ATTR std::atomic<TaskHandle_t> dpiFrameAllocOwner{nullptr};
static_assert(std::atomic<TaskHandle_t>::is_always_lock_free);
unsigned dpiAlignedRequests=0, dpiAlignedSuccesses=0;
bool reloadConfigureCalled=false;
esp_err_t reloadConfigResult=ESP_ERR_INVALID_STATE;
DRAM_ATTR dw_gdma_channel_handle_t reloadChannel=nullptr;
uint16_t* reloadSource=nullptr;
int reloadChannelId=-1;
DRAM_ATTR intr_handler_t originalBridgeIsr=nullptr;
DRAM_ATTR volatile uint32_t bridgeUnderruns=0;
DRAM_ATTR bool bridgeProbeInstalled=false;
portMUX_TYPE bridgeMux=portMUX_INITIALIZER_UNLOCKED;

void IRAM_ATTR countBridgeUnderruns(void* arg) {
  if (mipi_dsi_brg_ll_get_interrupt_status(&MIPI_DSI_BRIDGE) & MIPI_DSI_BRG_LL_EVENT_UNDERRUN) {
    portENTER_CRITICAL_ISR(&bridgeMux);
    ++bridgeUnderruns;
    portEXIT_CRITICAL_ISR(&bridgeMux);
  }
  originalBridgeIsr(arg); // Stock handler still owns interrupt acknowledgement and VSYNC.
}

uint32_t observedUnderruns() {
  portENTER_CRITICAL(&bridgeMux);
  const uint32_t count=bridgeUnderruns;
  portEXIT_CRITICAL(&bridgeMux);
  return count;
}

esp_err_t configureReload(dw_gdma_channel_handle_t chan) {
  reloadConfigureCalled=true;
  if (!reloadSource || (uintptr_t(reloadSource)&(reloadAlignment-1))) {
    reloadConfigResult=ESP_ERR_INVALID_STATE;
    return reloadConfigResult;
  }
  dw_gdma_block_transfer_config_t cfg={};
  cfg.src.addr=uint32_t(uintptr_t(reloadSource));
  cfg.src.burst_mode=DW_GDMA_BURST_MODE_INCREMENT;
  cfg.src.burst_items=DW_GDMA_BURST_ITEMS_512;
  cfg.src.burst_len=16;
  cfg.src.width=DW_GDMA_TRANS_WIDTH_64;
  cfg.dst.addr=MIPI_DSI_BRG_MEM_BASE;
  cfg.dst.burst_mode=DW_GDMA_BURST_MODE_FIXED;
  cfg.dst.burst_items=DW_GDMA_BURST_ITEMS_256;
  cfg.dst.burst_len=16;
  cfg.dst.width=DW_GDMA_TRANS_WIDTH_64;
  cfg.size=deck::FRAME_BYTES/8;
  esp_err_t err=dw_gdma_channel_config_transfer(chan,&cfg);
  if(err==ESP_OK) {
    dw_gdma_block_markers_t markers={};
    err=dw_gdma_channel_set_block_markers(chan,markers);
  }
  reloadConfigResult=err;
  reloadConfigured=err==ESP_OK;
  return err;
}
} // namespace

extern "C" {
void* __real_heap_caps_calloc(size_t,size_t,uint32_t);
esp_err_t __real_dw_gdma_new_channel(const dw_gdma_channel_alloc_config_t*,dw_gdma_channel_handle_t*);
esp_err_t __real_dw_gdma_channel_register_event_callbacks(dw_gdma_channel_handle_t,dw_gdma_event_callbacks_t*,void*);
esp_err_t __real_dw_gdma_channel_use_link_list(dw_gdma_channel_handle_t,dw_gdma_link_list_handle_t);
esp_err_t __real_esp_intr_alloc(int,int,intr_handler_t,void*,intr_handle_t*);
void mipi_dsi_bridge_isr_handler(void*);

// IDF a45de8cc esp_lcd_new_panel_dpi allocates each native framebuffer with
// heap_caps_calloc(1, fb_size, SPIRAM|8BIT|DMA). Intercept only that exact
// allocation, during reload creation, on the panel-init task. Normal DMA,
// other tasks, SDK allocations and all other boards keep the original path.
void* IRAM_ATTR __wrap_heap_caps_calloc(size_t n,size_t size,uint32_t caps) {
  if(n==1 && size==deck::FRAME_BYTES && caps==dpiFrameCaps) {
    const auto owner=dpiFrameAllocOwner.load(std::memory_order_acquire);
    if(owner && !xPortInIsrContext() && owner==xTaskGetCurrentTaskHandle()) {
      ++dpiAlignedRequests;
      void* p=heap_caps_aligned_calloc(reloadAlignment,n,size,caps);
      if(p)++dpiAlignedSuccesses;
      return p;
    }
  }
  return __real_heap_caps_calloc(n,size,caps);
}

esp_err_t __wrap_dw_gdma_new_channel(const dw_gdma_channel_alloc_config_t* config,dw_gdma_channel_handle_t* out) {
  if(!creatingDpi || !reloadRequested || !config || !out ||
     config->src.role!=DW_GDMA_ROLE_MEM || config->dst.role!=DW_GDMA_ROLE_PERIPH_DSI)
    return __real_dw_gdma_new_channel(config,out);
  if(reloadChannel || config->src.block_transfer_type!=DW_GDMA_BLOCK_TRANSFER_LIST ||
     config->dst.block_transfer_type!=DW_GDMA_BLOCK_TRANSFER_LIST) return ESP_ERR_INVALID_STATE;
  auto copy=*config;
  copy.src.block_transfer_type=DW_GDMA_BLOCK_TRANSFER_RELOAD;
  copy.dst.block_transfer_type=DW_GDMA_BLOCK_TRANSFER_RELOAD;
  const esp_err_t err=__real_dw_gdma_new_channel(&copy,out);
  if(err==ESP_OK)reloadChannel=*out;
  return err;
}

esp_err_t __wrap_dw_gdma_channel_register_event_callbacks(dw_gdma_channel_handle_t chan,dw_gdma_event_callbacks_t* cbs,void* ctx) {
  if(reloadChannel && chan==reloadChannel) {
    // Hardware repeats its block. Never install the SDK callback that
    // would try to restart a linked list on every completed frame.
    return creatingDpi ? ESP_OK : ESP_ERR_INVALID_STATE;
  }
  return __real_dw_gdma_channel_register_event_callbacks(chan,cbs,ctx);
}

esp_err_t IRAM_ATTR __wrap_dw_gdma_channel_use_link_list(dw_gdma_channel_handle_t chan,dw_gdma_link_list_handle_t list) {
  if(reloadChannel && chan==reloadChannel) {
    // Only the initial call from dpi_panel_init may configure the reload.
    // The SDK's ordinary cache-safe ISR still reaches the real function.
    if(!initializingDpi || reloadConfigured)return ESP_ERR_INVALID_STATE;
    return configureReload(chan);
  }
  return __real_dw_gdma_channel_use_link_list(chan,list);
}

esp_err_t __wrap_esp_intr_alloc(int source,int flags,intr_handler_t handler,void* arg,intr_handle_t* out) {
  if(creatingDpi && handler==mipi_dsi_bridge_isr_handler && !originalBridgeIsr) {
    originalBridgeIsr=handler;
    const esp_err_t err=__real_esp_intr_alloc(source,flags,countBridgeUnderruns,arg,out);
    if(err==ESP_OK)bridgeProbeInstalled=true;
    else originalBridgeIsr=nullptr;
    return err;
  }
  return __real_esp_intr_alloc(source,flags,handler,arg,out);
}
}

namespace p4Board {
namespace {
// EK79007 timing and register values from Waveshare's 7B Arduino board profile.
// https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-7B
static uint8_t b2[]={0x10}, r80[]={0x8b}, r81[]={0x78}, r82[]={0x84},
 r83[]={0x88}, r84[]={0xa8}, r85[]={0xe3}, r86[]={0x88};
struct lcd_init_cmd_t { int cmd; const void* data; size_t data_bytes; unsigned delay_ms; };
static const lcd_init_cmd_t panelInitCommands[] = {
 {0xb2,b2,1,0},{0x80,r80,1,0},{0x81,r81,1,0},{0x82,r82,1,0},
 {0x83,r83,1,0},{0x84,r84,1,0},{0x85,r85,1,0},{0x86,r86,1,0},
 {0x11,nullptr,0,120}
};
// Native IDF setup follows the revision-aware approach used in Keralots/TouchDeck
// src/deck_panel_dsi.cpp and the Waveshare BSP. Dashboard uses two scanout buffers.
static esp_ldo_channel_handle_t phyPower=nullptr;
static esp_lcd_panel_handle_t dpi=nullptr;
static esp_lcd_panel_io_handle_t panelCommandIo=nullptr;
static uint16_t* pixels=nullptr;
static void* second=nullptr;
// Static internal-RAM state: the callback may run with flash cache disabled.
static DRAM_ATTR StaticSemaphore_t refreshStorage;
static DRAM_ATTR SemaphoreHandle_t refreshSignal=nullptr;
static DRAM_ATTR portMUX_TYPE refreshMux=portMUX_INITIALIZER_UNLOCKED;
static DRAM_ATTR volatile uint32_t refreshCount=0;
static DRAM_ATTR uint32_t refreshGapCount=0;
static DRAM_ATTR uint32_t maxRefreshGapUs=0;
static DRAM_ATTR uint32_t intervalWorstGapUs=0, intervalLateFrames=0, lastLateUs=0;
static DRAM_ATTR int64_t lastRefreshUs=0;
struct RefreshGap { uint32_t atMs, durationUs; };
static DRAM_ATTR RefreshGap gapHistory[16]={};
static bool IRAM_ATTR onRefreshDone(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void*) {
 const int64_t now=esp_timer_get_time();
 portENTER_CRITICAL_ISR(&refreshMux);
 if(lastRefreshUs){
  const uint32_t gap=uint32_t(now-lastRefreshUs);
  if(gap>maxRefreshGapUs)maxRefreshGapUs=gap;
  if(gap>intervalWorstGapUs)intervalWorstGapUs=gap;
  if(gap>30000){
   ++intervalLateFrames;
   lastLateUs=uint32_t(now);
   gapHistory[refreshGapCount%16]={uint32_t(now/1000),gap};
   ++refreshGapCount;
  }
 }
 lastRefreshUs=now;++refreshCount;
 portEXIT_CRITICAL_ISR(&refreshMux);
 BaseType_t woken=pdFALSE;
 xSemaphoreGiveFromISR(refreshSignal,&woken);
 return woken==pdTRUE;
}
// Sequential PSRAM reads benefit from L2 autoload; flash operations can
// restore the boot cache configuration, so re-enable it before frame copies.
static void prefetchBegin(){
 struct l1_dcache_l2_autoload_config ac={};
 ac.order=CACHE_AUTOLOAD_POSITIVE;
 ac.trigger=CACHE_AUTOLOAD_MISS_TRIGGER;
 ac.ena0=1;ac.addr0=SOC_EXTRAM_LOW;ac.size0=SOC_EXTRAM_HIGH-SOC_EXTRAM_LOW;
 Cache_Config_L2_Cache_Autoload(&ac);
 Cache_Enable_L2_Cache_Autoload();
}
static void prefetchKeep(){
 if(!REG_GET_BIT(CACHE_L2_CACHE_AUTOLOAD_CTRL_REG,CACHE_L2_CACHE_AUTOLOAD_ENA))
  Cache_Enable_L2_Cache_Autoload();
}
using waveshareDma::Mode;
// Boot task owns this until panel initialisation returns; afterwards only
// the main task mutates it. The flush task reports fatal failures by panic,
// never races the main task for NVS and never switches drivers in place.
Mode bootMode=waveshareDma::Unavailable;
bool guardWriteFailed=false;
static bool saveMode(Mode mode) {
 Preferences prefs;
 if(!prefs.begin("wsdma",false))return false;
 const bool ok=prefs.putUChar("mode",uint8_t(mode))==1 &&
               prefs.getUChar("mode",255)==uint8_t(mode);
 prefs.end();
 if(ok){bootMode=mode;guardWriteFailed=false;}
 return ok;
}

static bool armReloadBoot() {
 using namespace waveshareDma;
 Preferences prefs;
 if(!prefs.begin("wsdma",false)){
   debugSerial.println("Waveshare DMA: NVS unavailable; original driver retained");
   return false;
 }
 Mode mode=Mode(prefs.getUChar("mode",uint8_t(Auto)));
 const auto* app=esp_app_get_description();
 if(!app){prefs.end();return false;}
 uint8_t identity[sizeof(app->app_elf_sha256)]{};
 const bool same=prefs.getBytesLength("elfsha")==sizeof(identity) &&
   prefs.getBytes("elfsha",identity,sizeof(identity))==sizeof(identity) &&
   memcmp(identity,app->app_elf_sha256,sizeof(identity))==0;
 if(!same){
   mode=forImage(mode,true);
   // Save reset state before identity. The old trial's "once" key is
   // deliberately ignored; new builds use the guarded default.
   if(prefs.putUChar("mode",uint8_t(mode))!=1 ||
      prefs.getUChar("mode",255)!=uint8_t(mode) ||
      prefs.putBytes("elfsha",app->app_elf_sha256,sizeof(identity))!=sizeof(identity) ||
      prefs.getBytes("elfsha",identity,sizeof(identity))!=sizeof(identity) ||
      memcmp(identity,app->app_elf_sha256,sizeof(identity))!=0){
     prefs.end();
     debugSerial.println("Waveshare DMA: cannot save firmware identity; original driver retained");
     return false;
   }
 }
 prefs.end();
 const auto reason=esp_reset_reason();
 const bool normal=reason==ESP_RST_SW || reason==ESP_RST_POWERON ||
                   reason==ESP_RST_EXT || reason==ESP_RST_DEEPSLEEP;
 mode=afterReset(mode,normal);
 const Mode attempt=arm(mode);
 if(attempt==Unavailable){
   if(mode!=Recovery && mode!=Locked && mode!=Disabled){
     debugSerial.println("Waveshare DMA: unknown mode; original driver retained");
     return false;
   }
   if(!saveMode(mode)){
     debugSerial.println("Waveshare DMA: cannot persist recovery state; original driver retained");
     return false;
   }
   debugSerial.println(mode==Recovery ? "Waveshare DMA: original driver (automatic recovery)" :
      mode==Locked ? "Waveshare DMA: original driver (retry failed; locked)" :
      "Waveshare DMA: original driver (manually disabled)");
   return false;
 }
 // Persist provisional state before any DMA channel is created.
 if(!saveMode(attempt)){
   debugSerial.println("Waveshare DMA: cannot persist boot guard; original driver retained");
   return false;
 }
 debugSerial.println(attempt==RetryPending ? "Waveshare DMA: automatic live reload retry" :
                    "Waveshare DMA: live reload enabled; validating startup");
 return true;
}

// Deliberately panic rather than perform a normal software restart: the
// persisted Pending/Active state must be treated as a failed attempt, and
// no flash writes may be made by a failing display task. The next boot
// selects the original driver. This also preserves a crash breadcrumb.
[[noreturn]] static void failReload(const char* reason, bool startup=false) {
 debugSerial.printf("Waveshare DMA: %s; recovering through original driver\n",reason);
 // A setup failure occurs in the boot task with caches enabled. Give the
 // native console a bounded chance to deliver the validation diagnostics.
 if(startup && usb_serial_jtag_is_driver_installed())
   (void)usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(50));
 abort();
}

static bool reloadRunning() {
 if(reloadChannelId<0 || reloadChannelId>=DW_GDMA_LL_CHANNELS_PER_GROUP)return false;
 const auto& regs=DW_GDMA.ch[reloadChannelId];
 return (DW_GDMA.chen0.val & (1u<<reloadChannelId)) &&
   regs.cfg0.src_multblk_type==DW_GDMA_BLOCK_TRANSFER_RELOAD &&
   regs.cfg0.dst_multblk_type==DW_GDMA_BLOCK_TRANSFER_RELOAD;
}

static bool reloadPosition(size_t& pos) {
 if(!reloadRunning() || !reloadSource)return false;
 // The P4 may expose a bus alias of PSRAM; compare the same low 28 bits
 // as the tested Guition reload implementation.
 pos=(DW_GDMA.ch[reloadChannelId].sar0.sar0-uint32_t(uintptr_t(reloadSource)))&0x0fffffffu;
 return pos<deck::FRAME_BYTES;
}

static bool validReloadChannelId() {
 return reloadChannelId>=0 && reloadChannelId<DW_GDMA_LL_CHANNELS_PER_GROUP;
}
static void logReloadRegisters(const char* phase) {
 if(!validReloadChannelId())return;
 const auto& regs=DW_GDMA.ch[reloadChannelId];
 debugSerial.printf("Waveshare DMA: %s ch=%d chen=0x%08lx src_mode=%u dst_mode=%u sar=0x%08lx source=0x%08lx block_ts=%lu\n",
   phase,reloadChannelId,(unsigned long)DW_GDMA.chen0.val,
   (unsigned)regs.cfg0.src_multblk_type,(unsigned)regs.cfg0.dst_multblk_type,
   (unsigned long)regs.sar0.sar0,(unsigned long)uintptr_t(reloadSource),
   (unsigned long)regs.block_ts0.block_ts);
}
static bool verifyReload() {
 // The exact upstream dpi_panel_init ignores the result of use_link_list
 // and enable_ctrl. ESP_OK from panel_init alone does not prove DMA setup.
 if(!reloadConfigureCalled || !reloadConfigured || !reloadChannel) {
   debugSerial.printf("Waveshare DMA: configure failed called=%d channel=%d result=%s (0x%x)\n",
      reloadConfigureCalled?1:0,reloadChannel?1:0,esp_err_to_name(reloadConfigResult),(unsigned)reloadConfigResult);
   return false;
 }
 const esp_err_t idResult=dw_gdma_channel_get_id(reloadChannel,&reloadChannelId);
 if(idResult!=ESP_OK || !validReloadChannelId()) {
   debugSerial.printf("Waveshare DMA: invalid channel id=%d result=%s (0x%x)\n",
     reloadChannelId,esp_err_to_name(idResult),(unsigned)idResult);
   return false;
 }
 if(!reloadRunning()) {
   logReloadRegisters("channel not running");
   return false;
 }
 size_t first=0;
 unsigned validSamples=0;
 for(unsigned i=0;i<40;++i) {
   size_t pos=0;
   if(reloadPosition(pos)) {
     if(validSamples && pos!=first) {
       debugSerial.printf("Waveshare DMA: reload verified ch=%d first=%u next=%u samples=%u\n",
         reloadChannelId,(unsigned)first,(unsigned)pos,validSamples+1);
       return true;
     }
     first=pos;++validSamples;
   }
   delay(2);
 }
 debugSerial.printf("Waveshare DMA: read head did not advance valid_samples=%u first=%u\n",
    validSamples,(unsigned)first);
 logReloadRegisters("read head verification failed");
 return false;
}

static uint32_t refreshSequence(){
 portENTER_CRITICAL(&refreshMux); uint32_t count=refreshCount; portEXIT_CRITICAL(&refreshMux); return count;
}
static bool step(const char* name, esp_err_t err){
 debugSerial.printf("DSI %s: %s (0x%x)\n",name,esp_err_to_name(err),(unsigned)err);
 return err==ESP_OK;
}
static bool beginNativePanel(){
 esp_ldo_channel_config_t power={};
 power.chan_id=3; power.voltage_mv=2500;
 if(!step("PHY power",esp_ldo_acquire_channel(&power,&phyPower))) return false;
 pinMode(33,OUTPUT); digitalWrite(33,LOW); delay(10); digitalWrite(33,HIGH); delay(20);
 esp_lcd_dsi_bus_config_t bc={};
 bc.bus_id=0; bc.num_data_lanes=2; bc.lane_bit_rate_mbps=1000;
 // Zero selects the IDF silicon-revision-specific PHY reference clock.
 esp_lcd_dsi_bus_handle_t bus=nullptr;
 if(!step("bus",esp_lcd_new_dsi_bus(&bc,&bus))) return false;
 esp_lcd_dbi_io_config_t ioCfg={};
 ioCfg.virtual_channel=0; ioCfg.lcd_cmd_bits=8; ioCfg.lcd_param_bits=8;
 esp_lcd_panel_io_handle_t io=nullptr;
 if(!step("command IO",esp_lcd_new_panel_io_dbi(bus,&ioCfg,&io))) return false;
 panelCommandIo=io;
 esp_lcd_dpi_panel_config_t pc={};
 pc.virtual_channel=0; pc.dpi_clk_src=MIPI_DSI_DPI_CLK_SRC_DEFAULT;
 // Experimental lower scanout bandwidth to isolate network-related flicker.
 // Stock 52 MHz is ~60.4 Hz; 46 MHz is ~53.4 Hz with unchanged porches.
 constexpr uint32_t pixelClockMHz=46;
 pc.dpi_clock_freq_mhz=pixelClockMHz; pc.pixel_format=LCD_COLOR_PIXEL_FORMAT_RGB565; pc.num_fbs=2;
 pc.video_timing.h_size=1024; pc.video_timing.v_size=600;
 pc.video_timing.hsync_pulse_width=10; pc.video_timing.hsync_back_porch=160; pc.video_timing.hsync_front_porch=160;
 pc.video_timing.vsync_pulse_width=1; pc.video_timing.vsync_back_porch=23; pc.video_timing.vsync_front_porch=12;
 // Scope the allocator override to this one synchronous SDK call.
 if(reloadRequested) {
   dpiAlignedRequests=0;dpiAlignedSuccesses=0;
   dpiFrameAllocOwner.store(xTaskGetCurrentTaskHandle(),std::memory_order_release);
 }
 creatingDpi=true;
 const esp_err_t created=esp_lcd_new_panel_dpi(bus,&pc,&dpi);
 creatingDpi=false;
 dpiFrameAllocOwner.store(nullptr,std::memory_order_release);
 if(reloadRequested)
   debugSerial.printf("Waveshare DMA: aligned framebuffer allocations %u/%u (128 bytes)\n",
     dpiAlignedSuccesses,dpiAlignedRequests);
 if(!step("DPI panel",created))return false;
 debugSerial.printf("Waveshare DSI: bridge underrun probe=%d\n",bridgeProbeInstalled?1:0);
 if(reloadRequested && !reloadChannel) {
   debugSerial.println("Waveshare DMA: DSI reload channel was not captured");
   return false;
 }
 for(const auto& cmd: panelInitCommands){
  if(!step("panel command",esp_lcd_panel_io_tx_param(io,cmd.cmd,cmd.data,cmd.data_bytes))) return false;
  if(cmd.delay_ms) delay(cmd.delay_ms);
 }
 // Framebuffers exist after new_panel_dpi, before video starts.
 void* fb=nullptr;
 if(!step("framebuffer",esp_lcd_dpi_panel_get_frame_buffer(dpi,2,&fb,&second))) return false;
 pixels=static_cast<uint16_t*>(fb);
 if(reloadRequested) {
   reloadSource=pixels;
   const unsigned a0=unsigned(uintptr_t(pixels)&(reloadAlignment-1));
   const unsigned a1=unsigned(uintptr_t(second)&(reloadAlignment-1));
   debugSerial.printf("Waveshare DMA: fb0=%p fb1=%p alignment remainder=%u/%u\n",
     static_cast<void*>(pixels),second,a0,a1);
   // Never enter video startup with a buffer that violates our copy path's
   // alignment contract; the SDK may ignore configuration failure.
   if(!pixels || !second || a0 || a1) {
     debugSerial.println("Waveshare DMA: invalid reload framebuffer alignment");
     return false;
   }
 }
 initializingDpi=reloadRequested;
 const esp_err_t video=esp_lcd_panel_init(dpi);
 initializingDpi=false;
 if(!step("video start",video))return false;
 if(reloadRequested && !verifyReload())return false;
 refreshSignal=xSemaphoreCreateBinaryStatic(&refreshStorage);
 if(!refreshSignal)return false;
 esp_lcd_dpi_panel_event_callbacks_t callbacks={};
 callbacks.on_refresh_done=onRefreshDone;
 if(!step("refresh callback",esp_lcd_dpi_panel_register_event_callbacks(dpi,&callbacks,nullptr)))return false;
 // The display continuously reads PSRAM through DW-GDMA. CPU/cache and
 // PPA traffic can otherwise starve scanout even when refresh callbacks
 // arrive on time. Give both DW-GDMA read ports maximum AXI QoS, as in
 // ESPHome's MIPI-DSI driver; keep write priority unchanged.
 constexpr uint32_t scanoutReadPriority=15;
 axi_icm_ll_set_dw_gdma_qos_arbiter_prio(0,AXI_ICM.mst_awqos_reg0.reg_gdma_mst1_awqos,scanoutReadPriority);
 axi_icm_ll_set_dw_gdma_qos_arbiter_prio(1,AXI_ICM.mst_awqos_reg0.reg_gdma_mst2_awqos,scanoutReadPriority);
 debugSerial.printf("Waveshare DSI: AXI DW-GDMA read QoS M0=%u M1=%u\n",
  (unsigned)AXI_ICM.mst_arqos_reg0.reg_gdma_mst1_arqos,
  (unsigned)AXI_ICM.mst_arqos_reg0.reg_gdma_mst2_arqos);
 debugSerial.printf("Waveshare SDK: PSRAM configured %d MHz\n", CONFIG_SPIRAM_SPEED);
 prefetchBegin();
 debugSerial.printf("Waveshare DSI IRAM: list=%d use=%d enable=%d timer=%d\n",
  esp_ptr_in_iram(reinterpret_cast<const void*>(dw_gdma_link_list_get_item)),
  esp_ptr_in_iram(reinterpret_cast<const void*>(dw_gdma_channel_use_link_list)),
  esp_ptr_in_iram(reinterpret_cast<const void*>(dw_gdma_channel_enable_ctrl)),
  esp_ptr_in_iram(reinterpret_cast<const void*>(esp_timer_get_time)));
 debugSerial.printf("Waveshare DSI: pixel clock=%u MHz, cache-safe=%d, GDMA IRAM=%d\n",
  (unsigned)pixelClockMHz,
#if CONFIG_LCD_DSI_ISR_CACHE_SAFE
  1,
#else
  0,
#endif
#if CONFIG_DW_GDMA_ISR_IRAM_SAFE
  1
#else
  0
#endif
 );
 return pixels!=nullptr;
}

static uint8_t address=0;

static bool readReg(uint16_t reg,uint8_t* out,size_t n) {
 Wire.beginTransmission(address); Wire.write(reg>>8); Wire.write(reg&255);
 if(Wire.endTransmission(false)!=0) return false;
 if(Wire.requestFrom(address,n)!=n) return false;
 for(size_t i=0;i<n;i++) out[i]=Wire.read();
 return true;
}
static void clearTouch(){
 Wire.beginTransmission(address); Wire.write(0x81); Wire.write(0x4e); Wire.write(0);
 Wire.endTransmission();
}

uint16_t* staging=nullptr;
uint16_t* fb[2]={};
uint8_t active=0;
int pending=-1;
uint32_t pendingAfter=0;
std::atomic<uint32_t> refreshTimeouts{0};
bool pwm=false;
// Development-only panel sleep trial; the existing 5 kHz PWM driver is
// unchanged. Keep touch, video DMA and the rest of the firmware running.
enum class PanelPower { Awake, Sleeping, Waking };
PanelPower panelPower=PanelPower::Awake;
uint8_t requestedBacklight=0;
bool panelWasLit=false, panelSleepTrialFailed=false;
uint32_t panelCommandAt=0;
constexpr uint32_t PANEL_SETTLE_MS=120;
void writeBacklight(uint8_t level);
bool submitPanelPowerCommand(int command){
 if(!panelCommandIo)return false;
 debugSerial.printf("Waveshare panel: submitting DCS 0x%02x\n",command);
 const esp_err_t err=esp_lcd_panel_io_tx_param(panelCommandIo,command,nullptr,0);
 debugSerial.printf("Waveshare panel: DCS 0x%02x submit=%s\n",command,esp_err_to_name(err));
 // IDF reports command submission, not a verified panel power state.
 return err==ESP_OK;
}
std::atomic<bool> shown{false};
uint32_t writes=0;
std::atomic<uint32_t> frames{0};
std::atomic<bool> reloadActive{false};
// Priority-inheriting task mutex, never acquired by the refresh ISR. Allocate
// before publishing reloadActive; there is no runtime mode switch.
StaticSemaphore_t reloadFlashStorage;
SemaphoreHandle_t reloadFlashGate=nullptr;
std::atomic<uint32_t> otaFlashWaits{0},otaFlashWaiters{0},reloadFlashWaits{0};
std::atomic<uint32_t> reloadTimeoutRetries{0};
std::atomic<uint32_t> reloadCopyFailures{0};
std::atomic<uint32_t> reloadSlowBands{0};
void writeBacklight(uint8_t level){if(pwm)ledcWrite(32,(unsigned(level)*1023)/255);++writes;}
bool touching=false;
TouchSample previous{};
}
// Active-low backlight: set the output latch before enabling the pad,
// then release any hold left by the previous software restart.
void prepareBacklight(){
 gpio_set_level(GPIO_NUM_32,1);
 gpio_set_direction(GPIO_NUM_32,GPIO_MODE_OUTPUT);
 gpio_hold_dis(GPIO_NUM_32);
}
void begin(){
 Wire.begin(7,8,100000);
 for(uint8_t a: {0x5d,0x14}) {address=a;uint8_t id[4]={};if(readReg(0x8140,id,4)&&id[0]=='9'&&id[1]=='1'&&id[2]=='1')break;address=0;}
 debugSerial.printf("Waveshare GT911 address: 0x%02x\n",address);
}
bool beginPanel(uint8_t, bool allocate){
 pwm=ledcAttach(32,5000,10)&&ledcOutputInvert(32,true);
 setBacklight(0);
 reloadRequested=allocate && armReloadBoot();
 if(!beginNativePanel()){
   if(reloadRequested)failReload("setup failed",true);
   return false;
 }
 fb[0]=pixels;fb[1]=static_cast<uint16_t*>(second);
 if(reloadRequested){
   reloadFlashGate=xSemaphoreCreateMutexStatic(&reloadFlashStorage);
   if(!reloadFlashGate)failReload("OTA flash gate setup failed",true);
 }
 reloadActive.store(reloadRequested,std::memory_order_release);
 if(reloadRequested)debugSerial.printf("Waveshare DMA: hardware reload active channel=%d\n",reloadChannelId);
 if(allocate) staging=static_cast<uint16_t*>(heap_caps_aligned_calloc(64,1,deck::FRAME_BYTES,MALLOC_CAP_SPIRAM));
 const bool ready=fb[0]&&fb[1]&&(!allocate||staging);
 if(!ready && reloadRequested)failReload("frame allocation failed",true);
 return ready;
}
void enableRadio(){delay(200);}
void blankBacklightForRestart(){
 // Never issue DSI commands from the shutdown handler.
 writeBacklight(0);
 if(pwm)ledcDetach(32);
 pwm=false;
 prepareBacklight();
 // Keep the active-low enable high while the display engine resets.
 gpio_hold_en(GPIO_NUM_32);
}
void setBacklight(uint8_t level){
 requestedBacklight=level;
 if(!level){writeBacklight(0);return;}
 if(panelPower==PanelPower::Awake){
  writeBacklight(level);
  panelWasLit=true;
 }
 // A sleeping/waking panel keeps the light at zero until the main-loop
 // state machine has submitted Sleep Out and the settling time has passed.
}
void pollPanelSleepTrial(){
 if(!panelCommandIo || !hasPresentedFrame() || panelSleepTrialFailed)return;
 const uint32_t now=millis();
 switch(panelPower){
 case PanelPower::Awake:
  // Do not send Sleep In during initial boot or before the first lit frame.
  if(!requestedBacklight && panelWasLit){
   if(submitPanelPowerCommand(0x10)){
    panelPower=PanelPower::Sleeping;
    panelCommandAt=millis();
   }else panelSleepTrialFailed=true;
  }
  break;
 case PanelPower::Sleeping:
  if(requestedBacklight && now-panelCommandAt>=PANEL_SETTLE_MS){
   if(submitPanelPowerCommand(0x11)){
    panelPower=PanelPower::Waking;
    panelCommandAt=millis();
   }else{
    // A failed submission must not leave the software permanently stuck.
    panelSleepTrialFailed=true;
    panelPower=PanelPower::Awake;
    writeBacklight(requestedBacklight);
    debugSerial.println("Waveshare panel: wake failed; reboot if image does not return");
   }
  }
  break;
 case PanelPower::Waking:
  if(now-panelCommandAt>=PANEL_SETTLE_MS){
   panelPower=PanelPower::Awake;
   writeBacklight(requestedBacklight);
   debugSerial.printf("Waveshare panel: wake settle complete, brightness=%u\n",(unsigned)requestedBacklight);
  }
  break;
 }
}
BacklightStats backlightStats(){return {ledcRead(32),ledcReadFreq(32),writes};}
bool hasPresentedFrame(){return shown.load();}
uint16_t* drawBuffer(){return staging;}
const uint16_t* scanoutBuffer(unsigned index){return index<2?fb[index]:nullptr;}
// Do not recycle either framebuffer until the submitted frame has had two
// actual refresh boundaries. A timeout retains ownership for the next call.
static bool settlePending(){
 if(pending<0)return true;
 const uint32_t start=millis();
 while(uint32_t(refreshSequence()-pendingAfter)<2){
  if(uint32_t(millis()-start)>=150){++refreshTimeouts;return false;}
  xSemaphoreTake(refreshSignal,pdMS_TO_TICKS(10));
 }
 active=uint8_t(pending);pending=-1;shown.store(true);++frames;return true;
}
// The display and OTA tasks both use this gate only in normal task context.
// Never hold it across logging, rendering/UI calls, networking or restart.
bool lockOtaFlash(){
 if(!reloadActive.load(std::memory_order_acquire))return false;
 if(xSemaphoreTake(reloadFlashGate,0)!=pdTRUE){
   otaFlashWaits.fetch_add(1,std::memory_order_relaxed);
   otaFlashWaiters.fetch_add(1,std::memory_order_release);
   const bool got=xSemaphoreTake(reloadFlashGate,portMAX_DELAY)==pdTRUE;
   otaFlashWaiters.fetch_sub(1,std::memory_order_release);
   if(!got)failReload("OTA flash gate wait failed");
 }
 return true;
}
void unlockOtaFlash(){xSemaphoreGive(reloadFlashGate);}

static bool checkReloadRunning(){
 // Do not sample a transient hardware state while an OTA flash call owns
 // the gate. The copy checks again under the gate, and idle health retries.
 if(xSemaphoreTake(reloadFlashGate,0)!=pdTRUE)return true;
 const bool running=reloadRunning();
 xSemaphoreGive(reloadFlashGate);
 if(running)return true;
 failReload("reload channel stopped");
}
bool readyToDrawFrame(){prefetchKeep();return staging!=nullptr&&(reloadActive.load()?checkReloadRunning():settlePending());}
ScanoutTarget idleScanoutTarget(){
 prefetchKeep();
 if(reloadActive.load())return checkReloadRunning()?ScanoutTarget{fb[1],1}:ScanoutTarget{nullptr,0};
 if(!settlePending())return {nullptr,0};
 return {fb[active^1],uint8_t(active^1)};
}

// Only the flush task writes framebuffer zero in live mode. Framebuffer one
// remains owned by that task until presentNativeScanout returns. Every retry
// compares all bands again; no unflushed band is ever considered complete.
enum class ReloadCopyResult { Complete, Timeout, ReadHeadTimeout, Stopped, InvalidBuffer, CacheFailure };
constexpr unsigned RELOAD_COPY_MAX_ATTEMPTS=3;
static ReloadCopyResult copyReloadFrame(){
 constexpr size_t bytes=deck::FRAME_BYTES, band=32768;
 static_assert(bytes%reloadAlignment==0 && band%reloadAlignment==0);
 auto* dst=reinterpret_cast<uint8_t*>(fb[0]);
 const auto* src=reinterpret_cast<const uint8_t*>(fb[1]);
 if(!dst || !src || (uintptr_t(dst)&(reloadAlignment-1)) || (uintptr_t(src)&(reloadAlignment-1)))
   return ReloadCopyResult::InvalidBuffer;
 // The deadline starts AFTER acquiring the flash gate. A flash erase may
 // legitimately take longer than 250 ms, but cannot interrupt this copy.
 const int64_t deadline=esp_timer_get_time()+250000;
 for(size_t off=0;off<bytes;off+=band){
   if(!reloadRunning())return ReloadCopyResult::Stopped;
   if(esp_timer_get_time()>=deadline)return ReloadCopyResult::Timeout;
   const size_t n=std::min(band,bytes-off);
   if(memcmp(dst+off,src+off,n)==0)continue;
   bool validHead=false;
   for(;;){
     if(!reloadRunning())return ReloadCopyResult::Stopped;
     if(esp_timer_get_time()>=deadline)
       return validHead?ReloadCopyResult::Timeout:ReloadCopyResult::ReadHeadTimeout;
     size_t pos=0;
     if(reloadPosition(pos)){
       validHead=true;
       const size_t ahead=(pos+bytes-off)%bytes;
       if(ahead>=n+bytes/8 && ahead<=3*bytes/4)break;
     }
     vTaskDelay(1);
   }
   const int64_t started=esp_timer_get_time();
   memcpy(dst+off,src+off,n);
   if(esp_cache_msync(dst+off,n,ESP_CACHE_MSYNC_FLAG_DIR_C2M)!=ESP_OK)return ReloadCopyResult::CacheFailure;
   if(esp_timer_get_time()-started>3000)reloadSlowBands.fetch_add(1,std::memory_order_relaxed);
 }
 shown.store(true);++frames;
 return ReloadCopyResult::Complete;
}
static const char* copyFailureReason(ReloadCopyResult result){
 switch(result){
   case ReloadCopyResult::Timeout: return "framebuffer copy deadline exceeded";
   case ReloadCopyResult::ReadHeadTimeout: return "DMA read head unavailable before deadline";
   case ReloadCopyResult::Stopped: return "reload channel stopped during copy";
   case ReloadCopyResult::InvalidBuffer: return "invalid reload framebuffer";
   case ReloadCopyResult::CacheFailure: return "framebuffer cache writeback failed";
   default: return "unexpected reload copy result";
 }
}
bool presentNativeScanout(const ScanoutTarget& t,const NativeScanoutWrite& write){
 if(reloadActive.load()){
   if(t.index!=1 || t.pixels!=fb[1])return false;
   for(unsigned attempt=1;attempt<=RELOAD_COPY_MAX_ATTEMPTS;++attempt){
     // Wait in task context, not in an ISR or a critical section. The OTA
     // task releases the mutex before any UI work, so the flush task can
     // safely wait here with its staging frame retained.
     if(xSemaphoreTake(reloadFlashGate,0)!=pdTRUE){
       reloadFlashWaits.fetch_add(1,std::memory_order_relaxed);
       if(xSemaphoreTake(reloadFlashGate,portMAX_DELAY)!=pdTRUE)
         failReload("framebuffer flash gate wait failed");
     }
     const auto result=copyReloadFrame();
     xSemaphoreGive(reloadFlashGate);
     // The flush task has higher priority than the OTA worker. Give a
     // queued writer a scheduling opportunity before another frame.
     if(otaFlashWaiters.load(std::memory_order_acquire))vTaskDelay(1);
     if(result==ReloadCopyResult::Complete)return true;
     const bool retryable=result==ReloadCopyResult::Timeout || result==ReloadCopyResult::ReadHeadTimeout;
     if(!retryable || attempt==RELOAD_COPY_MAX_ATTEMPTS){
       reloadCopyFailures.fetch_add(1,std::memory_order_relaxed);
       failReload(copyFailureReason(result));
     }
     reloadTimeoutRetries.fetch_add(1,std::memory_order_relaxed);
     debugSerial.printf("Waveshare DMA: %s; retry %u/%u\n",copyFailureReason(result),attempt+1,RELOAD_COPY_MAX_ATTEMPTS);
     // Give a waiting OTA writer a chance to acquire the released mutex.
     vTaskDelay(1);
   }
   return false; // all exhausted paths above panic; never acknowledge a partial frame
 }
 if(!settlePending()||!t.pixels||t.index!=(active^1)||t.pixels!=fb[t.index])return false;
 // The IDF DPI driver recognises the framebuffer base pointer and switches
 // buffers without copying. Limit cache writeback to rows covering damage.
 // Keep the checked writeback before handing the buffer to the driver.
 constexpr size_t rowBytes=1024*sizeof(uint16_t);
 size_t first=0,end=deck::FRAME_BYTES;
 if(write.count){
  if(write.count>NativeScanoutWrite::MaxRanges)return false;
  first=deck::FRAME_BYTES;end=0;
  for(size_t i=0;i<write.count;++i){
   const auto& range=write.ranges[i];
   if(range.start>=range.end||range.end>deck::FRAME_BYTES)return false;
   if(range.start<first)first=range.start;
   if(range.end>end)end=range.end;
  }
  first=(first/rowBytes)*rowBytes;
  end=((end+rowBytes-1)/rowBytes)*rowBytes;
 }
 if(esp_cache_msync(reinterpret_cast<uint8_t*>(t.pixels)+first,end-first,ESP_CACHE_MSYNC_FLAG_DIR_C2M|ESP_CACHE_MSYNC_FLAG_UNALIGNED)!=ESP_OK)return false;
 if(esp_lcd_panel_draw_bitmap(dpi,0,int(first/rowBytes),1024,int(end/rowBytes),t.pixels)!=ESP_OK)return false;
 pending=t.index;
 pendingAfter=refreshSequence();
 return settlePending();
}
bool presentFrame(){
 auto t=idleScanoutTarget();if(!t.pixels||!staging)return false;
 const int rot=deck::panelNativeRotation();const int w=deck::logicalW();
 if(rot==0){
  memcpy(t.pixels,staging,deck::FRAME_BYTES);
 }else for(int y=0;y<600;y++)for(int x=0;x<1024;x++){
 int lx=x,ly=y;
 switch(rot){case 1:lx=y;ly=1023-x;break;case 2:lx=1023-x;ly=599-y;break;case 3:lx=599-y;ly=x;break;}
 t.pixels[y*1024+x]=staging[ly*w+lx];}
 NativeScanoutWrite write{};return presentNativeScanout(t,write);
}
const uint16_t* lastPresentedFramebuffer(){return shown.load()?fb[active]:nullptr;}
uint32_t scanoutFrames(){return frames.load(std::memory_order_relaxed);}
uint32_t scanoutUnderruns(){
 uint32_t gaps,maxGap;
 portENTER_CRITICAL(&refreshMux);gaps=refreshGapCount;maxGap=maxRefreshGapUs;portEXIT_CRITICAL(&refreshMux);
 static uint32_t reported=0;
 if(gaps!=reported){
  uint32_t first=gaps-reported>16?gaps-16:reported;
  for(uint32_t i=first;i<gaps;++i){
   RefreshGap event;
   portENTER_CRITICAL(&refreshMux);event=gapHistory[i%16];portEXIT_CRITICAL(&refreshMux);
   debugSerial.printf("Waveshare DSI gap at %lu ms: %lu us (event %lu)\n",(unsigned long)event.atMs,(unsigned long)event.durationUs,(unsigned long)(i+1));
  }
  reported=gaps;
  debugSerial.printf("Waveshare DSI refresh gaps >30 ms: %lu, maximum %lu us\n",(unsigned long)gaps,(unsigned long)maxGap);
 }
 static uint32_t reportedTimeouts=0;
 const uint32_t timeouts=refreshTimeouts.load(std::memory_order_relaxed);
 if(timeouts!=reportedTimeouts){
   reportedTimeouts=timeouts;
   debugSerial.printf("Waveshare DSI framebuffer handoff timeouts: %lu\n",(unsigned long)reportedTimeouts);
 }
 static uint32_t reportedOtaWaits=0,reportedCopyWaits=0,reportedRetries=0;
 const uint32_t waits=otaFlashWaits.load(std::memory_order_relaxed);
 const uint32_t copyWaits=reloadFlashWaits.load(std::memory_order_relaxed);
 const uint32_t retries=reloadTimeoutRetries.load(std::memory_order_relaxed);
 if(waits!=reportedOtaWaits || copyWaits!=reportedCopyWaits || retries!=reportedRetries){
   reportedOtaWaits=waits;reportedCopyWaits=copyWaits;reportedRetries=retries;
   debugSerial.printf("Waveshare DMA: OTA flash waits=%lu, framebuffer flash waits=%lu, copy timeout retries=%lu\n",
                      (unsigned long)waits,(unsigned long)copyWaits,(unsigned long)retries);
 }
 return observedUnderruns();
}
uint32_t waveshareHandoffTimeouts(){return refreshTimeouts.load(std::memory_order_relaxed);}
bool waveshareUnderrunProbe(){return bridgeProbeInstalled;}
uint32_t waveshareReloadSlowBands(){return reloadSlowBands.load();}
uint32_t waveshareReloadCopyFailures(){return reloadCopyFailures.load();}
ScanoutTiming takeScanoutTiming(){
 portENTER_CRITICAL(&refreshMux);
 const ScanoutTiming timing{intervalWorstGapUs,intervalLateFrames,lastLateUs};
 intervalWorstGapUs=0;intervalLateFrames=0;
 portEXIT_CRITICAL(&refreshMux);
 return timing;
}
// No runtime takeover: changing modes always goes through a normal reboot.
bool testStaticReload(){return false;} bool testLiveReload(){return false;}
bool liveReloadActive(){return reloadActive.load(std::memory_order_acquire);}
const char* dmaBootStatus(){
 using namespace waveshareDma;
 switch(bootMode){
   case Active: case RetryActive: return liveReloadActive()?"active":"armed";
   case Pending: case RetryPending: return liveReloadActive()?"validating":"armed";
   case Auto: case RetryReady: return "armed";
   case Recovery: return "recovering";
   case Locked: return "locked";
   case Disabled: return "disabled";
   default: return "unavailable";
 }
}
void confirmDmaBoot(){
 using namespace waveshareDma;
 if(!liveReloadActive() || !hasPresentedFrame())return;
 const Mode validated=validate(bootMode);
 if(validated==Unavailable || guardWriteFailed)return;
 if(saveMode(validated))debugSerial.println("Waveshare DMA: live reload validated after healthy runtime");
 else {
   guardWriteFailed=true; // no repeated flash writes on every application loop
   debugSerial.println("Waveshare DMA: validation could not be persisted; provisional guard retained");
 }
}
bool rearmDmaRecovery(){
 using namespace waveshareDma;
 if(bootMode!=Recovery || !hasPresentedFrame() || guardWriteFailed)return false;
 if(!saveMode(RetryReady)){
   guardWriteFailed=true;
   debugSerial.println("Waveshare DMA: cannot persist retry; original driver retained");
   return false;
 }
 debugSerial.println("Waveshare DMA: healthy original driver; single automatic retry armed");
 return true;
}
bool setDmaBootEnabled(bool enabled){
 return saveMode(enabled?waveshareDma::Auto:waveshareDma::Disabled);
}
void pollDmaHealth(){
 if(!liveReloadActive())return;
 static uint32_t last=0;
 const uint32_t now=millis();
 if(now-last<500U)return;
 last=now;
 // A stopped DMA channel is fatal even on a static dashboard.
 (void)checkReloadRunning();
}
bool readTouch(TouchSample& sample){
 uint8_t status=0,point[8];
 if(!address||!readReg(0x814e,&status,1))return false;
 if(!(status&0x80)){sample=previous;return touching;}
 touching=false;
 if((status&15)>0&&(status&15)<=5&&readReg(0x814f,point,8)){
 int x=1023-(point[1]|(point[2]<<8)),y=599-(point[3]|(point[4]<<8));
 if(x>=0&&x<1024&&y>=0&&y<600){
 sample.nativeX=x;sample.nativeY=y;sample.fingers=status&15;
 switch(deck::panelNativeRotation()){case 1:sample.x=y;sample.y=1023-x;break;case 2:sample.x=1023-x;sample.y=599-y;break;case 3:sample.x=599-y;sample.y=x;break;default:sample.x=x;sample.y=y;}
 previous=sample;touching=true;}}
 clearTouch();return touching;
}
}
