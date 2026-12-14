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
#include <hal/axi_icm_ll.h>
#include <esp32p4/rom/cache.h>
#include <soc/cache_reg.h>
#include <soc/soc.h>
#include "debug_log.h"
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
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
static uint32_t refreshSequence(){
 portENTER_CRITICAL(&refreshMux); uint32_t count=refreshCount; portEXIT_CRITICAL(&refreshMux); return count;
}
static bool step(const char* name, esp_err_t err){
 Serial.printf("DSI %s: %s (0x%x)\n",name,esp_err_to_name(err),(unsigned)err);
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
 if(!step("DPI panel",esp_lcd_new_panel_dpi(bus,&pc,&dpi))) return false;
 for(const auto& cmd: panelInitCommands){
  if(!step("panel command",esp_lcd_panel_io_tx_param(io,cmd.cmd,cmd.data,cmd.data_bytes))) return false;
  if(cmd.delay_ms) delay(cmd.delay_ms);
 }
 if(!step("video start",esp_lcd_panel_init(dpi))) return false;
 void* fb=nullptr;
 if(!step("framebuffer",esp_lcd_dpi_panel_get_frame_buffer(dpi,2,&fb,&second))) return false;
 pixels=static_cast<uint16_t*>(fb);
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
uint32_t refreshTimeouts=0;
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
uint32_t writes=0, frames=0;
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
 Serial.printf("Waveshare GT911 address: 0x%02x\n",address);
}
bool beginPanel(uint8_t, bool allocate){
 pwm=ledcAttach(32,5000,10)&&ledcOutputInvert(32,true);
 setBacklight(0);
 if(!beginNativePanel())return false;
 fb[0]=pixels;fb[1]=static_cast<uint16_t*>(second);
 if(allocate) staging=static_cast<uint16_t*>(heap_caps_aligned_calloc(64,1,deck::FRAME_BYTES,MALLOC_CAP_SPIRAM));
 return fb[0]&&fb[1]&&(!allocate||staging);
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
bool readyToDrawFrame(){prefetchKeep();return staging!=nullptr&&settlePending();}
ScanoutTarget idleScanoutTarget(){prefetchKeep();if(!settlePending())return {nullptr,0};return {fb[active^1],uint8_t(active^1)};}
bool presentNativeScanout(const ScanoutTarget& t,const NativeScanoutWrite& write){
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
uint32_t scanoutFrames(){return frames;}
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
 return refreshTimeouts;
}
ScanoutTiming takeScanoutTiming(){
 portENTER_CRITICAL(&refreshMux);
 const ScanoutTiming timing{intervalWorstGapUs,intervalLateFrames,lastLateUs};
 intervalWorstGapUs=0;intervalLateFrames=0;
 portEXIT_CRITICAL(&refreshMux);
 return timing;
}
bool testStaticReload(){return false;} bool testLiveReload(){return false;} bool liveReloadActive(){return false;}
void confirmDmaBoot(){} bool setDmaBootEnabled(bool){return false;}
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
