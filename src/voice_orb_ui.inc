// Included by deck_ui.cpp inside namespace deckui. Owner-loop LVGL only.
// The top layer is not part of the dashboard page tree; no page switching,
// display wake, audio, or persistent module/ELF pointers.
static lv_obj_t* orbRoot=nullptr;
static lv_obj_t* orbArt=nullptr;
static lv_obj_t* orbCaption=nullptr;
static uint8_t orbPhase=0,orbAlpha=255;
static uint32_t orbColour=0,orbAccent=0,orbFrameAt=0,orbExitAt=0,orbAnimStart=0;
static bool orbDim=false,orbDismissed=false,orbHasCaptions=false,orbFading=false;
static String orbCaptionText;
static int orbW=0,orbH=0;
static uint32_t orbLastPhase=0;
static uint16_t* orbPixels=nullptr;
static uint32_t* orbMap=nullptr;
static uint16_t* orbPalette=nullptr;
static lv_image_dsc_t orbImage{};
static unsigned orbSide=0;
static orb_raster::Ramps orbRamps;
static orb_raster::Motion orbMotion;
static uint32_t orbPaletteColour=0,orbPaletteAccent=0;
static bool orbPaletteValid=false,orbPaletteDim=false;
static void orbReleaseRaster(){
  if(orbPixels)lv_image_cache_drop(&orbImage);
  heap_caps_free(orbPixels);heap_caps_free(orbMap);heap_caps_free(orbPalette);
  orbPixels=nullptr;orbMap=nullptr;orbPalette=nullptr;orbImage={};
  orbSide=0;orbPaletteValid=false;
}
static bool orbPrepareRaster(unsigned side){
  const size_t count=size_t(side)*side;
  orbPixels=static_cast<uint16_t*>(heap_caps_malloc(count*sizeof(uint16_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  orbMap=static_cast<uint32_t*>(heap_caps_malloc(count*sizeof(uint32_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  orbPalette=static_cast<uint16_t*>(heap_caps_malloc(orb_raster::paletteSize*sizeof(uint16_t),MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
  if(!orbPixels||!orbMap||!orbPalette){orbReleaseRaster();return false;}
  orbSide=side;orb_raster::geometry(orbMap,side);orbRamps.init();
  std::fill(orbPixels,orbPixels+count,orb_raster::background565);
  orbImage.header.magic=LV_IMAGE_HEADER_MAGIC;orbImage.header.cf=LV_COLOR_FORMAT_RGB565;
  orbImage.header.w=orbImage.header.h=side;orbImage.header.stride=side*2;
  orbImage.data_size=count*2;orbImage.data=reinterpret_cast<const uint8_t*>(orbPixels);
  return true;
}
static void orbRenderRaster(){
  if(!orbPaletteValid||orbPaletteColour!=orbColour||orbPaletteAccent!=orbAccent||orbPaletteDim!=orbDim){
    orb_raster::palette(orbPalette,orbColour,orbAccent,orbDim);
    orbPaletteColour=orbColour;orbPaletteAccent=orbAccent;orbPaletteDim=orbDim;orbPaletteValid=true;
  }
  orb_raster::render(orbPixels,orbMap,orbSide,orbPalette,orbRamps,orbMotion);
  lv_image_cache_drop(&orbImage);lv_obj_invalidate(orbArt);
}
static void orbRootDeleted(lv_event_t*){
  orbRoot=orbArt=orbCaption=nullptr;
  orbCaptionText="";
}
static void orbDestroy(){
  if(orbRoot){if(touchIsDown())touchSuppressUntilRelease();lv_obj_delete(orbRoot);}
  orbRoot=orbArt=orbCaption=nullptr;orbFading=false;orbPhase=0;orbReleaseRaster();
}
static void orbDismiss(lv_event_t*){orbDismissed=true;}
static uint32_t orbBlend(uint32_t from,uint32_t to){
  uint32_t result=0;
  for(unsigned shift=0;shift<=16;shift+=8){
    const int a=(from>>shift)&255,b=(to>>shift)&255,d=b-a;
    const int step=d==0?0:d>0?std::max(1,d/4):std::min(-1,d/4);
    result|=uint32_t(a+step)<<shift;
  }
  return result;
}
static void orbDraw(lv_event_t* e){
  auto* layer=lv_event_get_layer(e);if(!layer)return;
  lv_area_t a;lv_obj_get_coords(lv_event_get_target_obj(e),&a);
  const float cx=(a.x1+a.x2)*0.5f,cy=(a.y1+a.y2)*0.5f;
  const float side=std::min(lv_area_get_width(&a),lv_area_get_height(&a));
  const float base=side*0.34f;
  // Bounded frame time/working set. No image buffers or malloc in this code.
  const float time=float(uint32_t(orbFrameAt-orbAnimStart))*0.001f;
#if defined(BOARD_IS_JC8012P4A1C)
  constexpr unsigned count=36;
#else
  constexpr unsigned count=24;
#endif
  struct XY{int32_t x,y;};XY pts[count+1];
  const float speed=orbPhase==2?1.7f:orbPhase==3?2.7f:1.05f;
  const float brightness=(orbDim?0.30f:1.0f)*float(orbAlpha)/255.0f;
  // A few translucent discs give the centre a subdued radial haze.
  for(unsigned glow=0;glow<5;++glow){
    const int radius=int(base*(1.15f-0.17f*glow));
    lv_area_t halo={int32_t(cx)-radius,int32_t(cy)-radius,int32_t(cx)+radius,int32_t(cy)+radius};
    lv_draw_rect_dsc_t d;lv_draw_rect_dsc_init(&d);
    d.bg_color=lv_color_hex(orbColour);d.bg_opa=lv_opa_t(5*brightness);d.radius=radius;d.border_opa=0;
    lv_draw_rect(layer,&d,&halo);
  }
  for(unsigned ring=0;ring<2;++ring){
    const float offset=ring*2.25f;
    for(unsigned i=0;i<=count;++i){
      const float angle=float(i%count)*6.283185307f/count;
      const float r=base*(1.0f+0.085f*sinf(angle*3+time*speed+offset)
             +0.055f*sinf(angle*5-time*0.9f+offset)
             +(orbPhase==3?0.055f:0.022f)*sinf(time*speed*2.0f));
      pts[i]={int32_t(cx+cosf(angle)*r),int32_t(cy+sinf(angle)*r)};
    }
    const uint32_t col=ring?orbAccent:orbColour;
    // Three soft strokes approximate a glow without a large blurred texture.
    for(unsigned pass=0;pass<3;++pass){
      lv_draw_line_dsc_t d;lv_draw_line_dsc_init(&d);
      d.color=lv_color_hex(col);
      d.width=std::max(1,int(side*(pass==0?0.055f:pass==1?0.023f:0.007f)));
      d.opa=lv_opa_t((pass==0?18:pass==1?53:224)*brightness);
      d.round_start=1;d.round_end=1;
      for(unsigned i=0;i<count;++i){
        d.p1.x=pts[i].x;d.p1.y=pts[i].y;d.p2.x=pts[i+1].x;d.p2.y=pts[i+1].y;
        lv_draw_line(layer,&d);
      }
    }
  }
}
static void orbCreate(bool captions){
  orbW=logicalW();orbH=logicalH();orbHasCaptions=captions;orbAnimStart=millis();orbMotion={};
  portENTER_CRITICAL(&s_mux);
  sh.swipeEnabled=false;
  portEXIT_CRITICAL(&s_mux);
  orbRoot=lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(orbRoot);
  lv_obj_set_size(orbRoot,orbW,orbH);lv_obj_center(orbRoot);
  lv_obj_set_style_bg_color(orbRoot,lv_color_hex(0x090a12),0);
  lv_obj_set_style_bg_opa(orbRoot,LV_OPA_COVER,0);
  lv_obj_add_flag(orbRoot,LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(orbRoot,LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_add_event_cb(orbRoot,orbRootDeleted,LV_EVENT_DELETE,nullptr);
  lv_obj_add_event_cb(orbRoot,orbDismiss,LV_EVENT_CLICKED,nullptr);
  // A bounded bitmap replaces hundreds of LVGL draw calls. Retain the
  // existing vector renderer if the temporary PSRAM allocation fails.
#if defined(BOARD_IS_JC8012P4A1C) || defined(BOARD_IS_WAVESHARE_7B)
  constexpr int maxSide=320;
#else
  constexpr int maxSide=224;
#endif
  const int side=std::max(2,std::min(maxSide,std::min(orbW,orbH)*(captions?63:80)/100)&~1);
  if(orbPrepareRaster(unsigned(side))){
    orbArt=lv_image_create(orbRoot);
    lv_obj_remove_style_all(orbArt);lv_image_set_src(orbArt,&orbImage);
  }else{
    orbArt=lv_obj_create(orbRoot);lv_obj_remove_style_all(orbArt);
    lv_obj_add_event_cb(orbArt,orbDraw,LV_EVENT_DRAW_MAIN,nullptr);
  }
  lv_obj_remove_flag(orbArt,(lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
  lv_obj_set_size(orbArt,side,side);
  lv_obj_align(orbArt,LV_ALIGN_CENTER,0,captions?-orbH/6:0);
  if(captions){
    orbCaption=lv_label_create(orbRoot);
    lv_obj_remove_flag(orbCaption,(lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE));
    lv_obj_set_style_text_color(orbCaption,lv_color_hex(0xd7dce8),0);
    lv_obj_set_style_text_font(orbCaption,deckTextFont(orbW<500?14:20),0);
    lv_obj_set_style_text_align(orbCaption,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_set_size(orbCaption,orbW*86/100,orbH/4);
    lv_label_set_long_mode(orbCaption,LV_LABEL_LONG_DOT);
    lv_obj_align(orbCaption,LV_ALIGN_BOTTOM_MID,0,-orbH/14);
    lv_label_set_text(orbCaption,"");
  }
}
// Call even when nothing is showing: module stop/disable, lock, system screen,
// idle sleep, screen-off and OTA must remove the overlay immediately.
static void orbTick(bool allowed){
  if(!orbRoot&&orbPixels)orbReleaseRaster(); // external top-layer teardown
  deck::VoiceOrbSnapshot next;
  const bool enabled=deck::nativeVoiceOrbSnapshot(next);
  if(!enabled){orbDismissed=false;orbLastPhase=0;orbDestroy();return;}
  if(!next.phase){orbDismissed=false;orbLastPhase=0;}
  else{
    if(next.phase==1&&orbLastPhase!=1)orbDismissed=false;
    orbLastPhase=next.phase;
  }
  if(!allowed||orbDismissed){orbDestroy();return;}
  const uint32_t now=millis();
  if(!next.phase){
    if(!orbRoot)return;
    if(!orbFading){orbFading=true;orbExitAt=now;}
    const uint32_t elapsed=now-orbExitAt;
    if(elapsed>=200){orbDestroy();return;}
    if(now-orbFrameAt<40)return;
    orbFrameAt=now;orbAlpha=uint8_t(255-elapsed*255/200);
    lv_obj_set_style_bg_opa(orbRoot,orbAlpha,0);
    if(orbPixels)lv_obj_set_style_image_opa(orbArt,orbAlpha,0);
    if(orbCaption)lv_obj_set_style_text_opa(orbCaption,orbAlpha,0);
    lv_obj_invalidate(orbArt);
    return;
  }
  const bool rebuild=!orbRoot||orbW!=logicalW()||orbH!=logicalH()||orbHasCaptions!=next.captions;
  const bool wasFading=orbFading;
  orbFading=false;orbAlpha=255;
  if(rebuild){orbDestroy();orbCreate(next.captions);}
  if(wasFading&&!rebuild){
    lv_obj_set_style_bg_opa(orbRoot,LV_OPA_COVER,0);
    if(orbPixels)lv_obj_set_style_image_opa(orbArt,LV_OPA_COVER,0);
    if(orbCaption)lv_obj_set_style_text_opa(orbCaption,LV_OPA_COVER,0);
  }
  orbPhase=next.phase;
  const bool dim=nightBrightnessActive()||currentBacklightLevel()<=64;
  const bool dimChanged=orbDim!=dim;orbDim=dim;
  if(orbCaption){
    char caption[260];
    snprintf(caption,sizeof(caption),"%s%s%s",next.heard,(next.heard[0]&&next.reply[0])?"\n":"",next.reply);
    if(orbCaptionText!=caption){orbCaptionText=caption;lv_label_set_text(orbCaption,orbCaptionText.c_str());}
    if(rebuild||dimChanged)lv_obj_set_style_text_color(orbCaption,lv_color_hex(orbDim?0x737b89:0xd7dce8),0);
  }
#if defined(BOARD_IS_JC8012P4A1C) || defined(BOARD_IS_WAVESHARE_7B)
  const uint32_t frameMs=orbPixels?33:50;
#else
  const uint32_t frameMs=orbPixels?50:83;
#endif
  if(rebuild||dimChanged||now-orbFrameAt>=frameMs){
    orbColour=rebuild?next.colour:orbBlend(orbColour,next.colour);
    orbAccent=rebuild?next.accent:orbBlend(orbAccent,next.accent);
    if(orbPixels){
      if(!rebuild&&!wasFading)orbMotion.advance(now-orbFrameAt,orbPhase);
      orbRenderRaster();
    }else lv_obj_invalidate(orbArt);
    orbFrameAt=rebuild?millis():now;
  }
}
