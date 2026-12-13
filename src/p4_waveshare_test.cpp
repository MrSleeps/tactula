// Standalone Waveshare 7B hardware diagnostic. No radio or persistent writes.
#if defined(BOARD_IS_WAVESHARE_7B_TEST)
#include <Arduino.h>
#include <Wire.h>
#include <Arduino_GFX_Library.h>
#include <esp_lcd_mipi_dsi.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_ldo_regulator.h>
#include <esp_cache.h>

// EK79007 timing and register values from Waveshare's 7B Arduino board profile.
// https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-7B
static uint8_t b2[]={0x10}, r80[]={0x8b}, r81[]={0x78}, r82[]={0x84},
 r83[]={0x88}, r84[]={0xa8}, r85[]={0xe3}, r86[]={0x88};
static const lcd_init_cmd_t panelInitCommands[] = {
 {0xb2,b2,1,0},{0x80,r80,1,0},{0x81,r81,1,0},{0x82,r82,1,0},
 {0x83,r83,1,0},{0x84,r84,1,0},{0x85,r85,1,0},{0x86,r86,1,0},
 {0x11,nullptr,0,120}
};
// Native IDF setup follows the revision-aware approach used in Keralots/TouchDeck
// src/deck_panel_dsi.cpp and the Waveshare BSP. Keep the diagnostic single-buffered.
static esp_ldo_channel_handle_t phyPower=nullptr;
static esp_lcd_panel_handle_t dpi=nullptr;
static uint16_t* pixels=nullptr;
static bool step(const char* name, esp_err_t err){
 Serial.printf("DSI %s: %s (0x%x)\n",name,esp_err_to_name(err),(unsigned)err);
 return err==ESP_OK;
}
static bool beginPanel(){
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
 esp_lcd_dpi_panel_config_t pc={};
 pc.virtual_channel=0; pc.dpi_clk_src=MIPI_DSI_DPI_CLK_SRC_DEFAULT;
 pc.dpi_clock_freq_mhz=52; pc.pixel_format=LCD_COLOR_PIXEL_FORMAT_RGB565; pc.num_fbs=1;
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
 if(!step("framebuffer",esp_lcd_dpi_panel_get_frame_buffer(dpi,1,&fb))) return false;
 pixels=static_cast<uint16_t*>(fb);
 return pixels!=nullptr;
}
// Use GFX only for raster drawing, not its DSI transport.
class DiagnosticCanvas: public Arduino_GFX {
 public:
 DiagnosticCanvas():Arduino_GFX(1024,600){}
 bool begin(int32_t = GFX_NOT_DEFINED) override {return beginPanel();}
 void writePixelPreclipped(int16_t x,int16_t y,uint16_t color) override {
  if(pixels && x>=0 && x<1024 && y>=0 && y<600) pixels[y*1024+x]=color;
 }
};
static DiagnosticCanvas gfx;
static void flushPixels(){
 if(pixels) esp_cache_msync(pixels,1024*600*2,ESP_CACHE_MSYNC_FLAG_DIR_C2M|ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}
static uint8_t address=0;
static bool displayOk=false, pwmOk=false;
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
static void brightness(unsigned p){
 if(pwmOk) ledcWrite(32,p*1023/100);
 Serial.printf("Backlight %u%%\n",p);
}
void setup(){
 Serial.begin(115200); delay(1500);
 Serial.printf("Waveshare 7B diagnostic: flash=%u PSRAM=%u\n",ESP.getFlashChipSize(),ESP.getPsramSize());
 pwmOk=ledcAttach(32,5000,10)&&ledcOutputInvert(32,true);
 brightness(0);
 displayOk=gfx.begin();
 Serial.printf("Display: %s\n",displayOk?"OK":"FAILED");
 if(displayOk){
  gfx.fillScreen(0); gfx.fillRect(0,0,341,100,0xf800);
  gfx.fillRect(341,0,341,100,0x07e0); gfx.fillRect(682,0,342,100,0x001f);
  gfx.setCursor(30,140); gfx.setTextColor(0xffff); gfx.setTextSize(3);
  gfx.println("Tactula / Waveshare 7B");
  gfx.println("Touch to draw; serial: 1, 5, 0 (10%), f (100%)");
  flushPixels();
  brightness(100);
 }
 Wire.begin(7,8,100000); delay(200);
 for(uint8_t a: {0x5d,0x14}){
  address=a; uint8_t id[4]={};
  if(readReg(0x8140,id,4)&&id[0]=='9'&&id[1]=='1'&&id[2]=='1'){
   Serial.printf("GT911 at 0x%02x: %.4s\n",a,(char*)id); break;
  }
  address=0;
 }
 if(!address) Serial.println("GT911 not detected");
}
void loop(){
 if(Serial.available()){
  switch(Serial.read()){case '1':brightness(1);break;case '5':brightness(5);break;
   case '0':brightness(10);break;case 'f':brightness(100);break;}
 }
 uint8_t status=0, point[8];
 if(address&&readReg(0x814e,&status,1)&&(status&0x80)){
  if((status&15)>0&&(status&15)<=5&&readReg(0x814f,point,8)){
   int x=1023-(point[1]|(point[2]<<8)), y=599-(point[3]|(point[4]<<8));
   if(x>=0&&x<1024&&y>=0&&y<600){
    Serial.printf("Touch %d,%d\n",x,y);
    if(displayOk) {gfx.fillCircle(x,y,5,0xffff); flushPixels();}
   }
  }
  clearTouch();
 }
 delay(20);
}
#endif
