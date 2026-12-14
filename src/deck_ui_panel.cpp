// Deck UI: the quick panel and the frosted glass behind it.
#include "deck_ui_int.h"
#include "config.h"

namespace deckui {

// --- Quick panel ------------------------------------------------------------------------
// Pulled down from the top edge. Lives on LVGL's top layer so page images
// never include it. The container is QP_LIP rows taller than what shows and
// sits that much above the screen edge when open, which hides its top
// rounded corners; the compositor skips those rows.
static int s_qpHeight = 196;
static bool s_frameShortcut = false;
constexpr int QP_LIP = 20;
constexpr int QP_CHIP_INSET = 12;
constexpr int QP_CHIP_GAP = 4;
constexpr int QP_CHIP_PAD_X = 10;
constexpr uint32_t C_SCREEN_ACCENT = 0x927DFF;
constexpr uint32_t C_LIGHT_ACCENT = 0x48A5FF;

// Top bar (page name, WiFi, clock) shown; owner setting, NVS "deckui"/"hdr".
bool s_header = true;

QuickPanel s_qp = {};
static lv_obj_t* s_wifiIcon = nullptr;

// Icon and UI text use separate labels, not the legacy symbol fallback.
static bool qpSetMdi(lv_obj_t* label, const char* name, int px) {
  const uint32_t cp = iconCodepoint(name);
  const lv_font_t* font = cp ? iconFont(px, cp) : nullptr;
  lv_font_glyph_dsc_t dsc{};
  if (!font || !lv_font_get_glyph_dsc(font, &dsc, cp, 0) || !dsc.box_h) return false;
  char glyph[5];
  iconUtf8(cp, glyph);
  lv_obj_set_style_text_font(label, font, 0);
  lv_label_set_text(label, glyph);
  lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_remove_flag(label, LV_OBJ_FLAG_SCROLLABLE);
  return true;
}

void qpMarkStale() { s_qp.stale = s_qp.snap != nullptr; }

uint8_t& screenLevelRef() {
  if (nightWakeActive()) return presenceSettings.nightWakeLevel;
  return nightBrightnessActive() ? backlightSettings.nightBrightness : brightness;
}

bool ledUsable() { return ledSettings.enabled && ledPinValid(); }

uint8_t& lightLevelRef() {
  return ledNightActive() ? ledSettings.nightBrightness : ledSettings.brightness;
}

void qpSyncValues() {
  if (!s_qp.box) return;
  const bool night = nightBrightnessActive();
  s_qp.lastNight = night;
  s_qp.lastNightWake = nightWakeActive();
  lv_label_set_text(s_qp.screenLbl, nightWakeActive() ? "Screen (wake)" : night ? "Screen (night)" : (logicalW() < 400 ? "Screen" : "Screen brightness"));
  lv_slider_set_value(s_qp.screenSlider, screenLevelRef(), LV_ANIM_OFF);
  lv_label_set_text_fmt(s_qp.screenVal, "%d%%", (screenLevelRef() * 100 + 127) / 255);
  lv_label_set_text(s_qp.lightLbl, ledNightActive() ? "LED (night)" : (logicalW() < 400 ? "LED" : "LED brightness"));
  if (ledUsable()) {
    lv_obj_remove_state(s_qp.lightSlider, LV_STATE_DISABLED);
    const uint8_t lv = ledNightActive() ? ledSettings.nightBrightness : ledDayLevel();
    lv_slider_set_value(s_qp.lightSlider, lv, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_qp.lightVal, "%d%%", (lv * 100 + 127) / 255);
  } else {
    lv_obj_add_state(s_qp.lightSlider, LV_STATE_DISABLED);
    lv_slider_set_value(s_qp.lightSlider, 0, LV_ANIM_OFF);
    lv_label_set_text(s_qp.lightVal, "off");
  }
  if (night) lv_obj_add_state(s_qp.nightBtn, LV_STATE_CHECKED);
  else lv_obj_remove_state(s_qp.nightBtn, LV_STATE_CHECKED);
  qpMarkStale();
}

void setChip(lv_obj_t* chip, const String& text, bool good) {
  lv_obj_t* lbl = lv_obj_get_child(chip, 0);
  if (strcmp(lv_label_get_text(lbl), text.c_str()) == 0) return;
  lv_label_set_text(lbl, text.c_str());
  const lv_color_t colour = lv_color_hex(good ? (themeUsesModernLayout(s_theme) ? 0x69D7AE : C_OK) : (themeUsesModernLayout(s_theme) ? 0xF2B58A : C_CLOCK));
  lv_obj_set_style_text_color(lbl, colour, 0);
  if (chip == s_qp.wifi && s_wifiIcon) lv_obj_set_style_text_color(s_wifiIcon, colour, 0);
  qpMarkStale();
}

// Link status, every 2 s. RSSI is rounded so a jittery signal does not keep
// invalidating the panel image.
void qpUpdateStatus(bool force) {
  if (!s_qp.box) return;
  const uint32_t now = millis();
  if (!force && now - s_qp.lastStatus < 2000) return;
  s_qp.lastStatus = now;
  if (!touchIsDown() && (s_qp.lastNight != nightBrightnessActive() ||
      s_qp.lastNightWake != nightWakeActive())) qpSyncValues();
  const bool wifi = WiFi.status() == WL_CONNECTED;
  const int rssi = wifi ? (WiFi.RSSI() / 5) * 5 : 0;
  setChip(s_qp.wifi, wifi ? String(rssi) + " dBm" : String("offline"), wifi);
  const HaLink hl = haLink();
  const bool haOnline = hl == HA_CONNECTED;
  setChip(s_qp.ha, haOnline ? String("HA online") : String("HA ") + haLinkName(hl), haOnline);
  setChip(s_qp.ip, wifi ? WiFi.localIP().toString() : String("-"), wifi);
}

lv_obj_t* qpChip(lv_obj_t* parent, int textWidth) {
  lv_obj_t* c = lv_obj_create(parent);
  lv_obj_remove_style_all(c);
  lv_obj_set_size(c, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(c, lv_color_hex(C_CHIP), 0);
  lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(c, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_pad_hor(c, QP_CHIP_PAD_X, 0);
  lv_obj_set_style_pad_ver(c, 2, 0);
  lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_t* l = lv_label_create(c);
  lv_obj_set_style_max_width(l, textWidth, 0);
  lv_obj_set_height(l, lv_font_get_line_height(lv_obj_get_style_text_font(l, LV_PART_MAIN)));
  lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
  lv_label_set_text(l, "");
  return c;
}

lv_obj_t* qpSlider(lv_obj_t* parent, int x, int y, int w, uint32_t accent) {
  lv_obj_t* sl = lv_slider_create(parent);
  lv_obj_set_pos(sl, x, y);
  lv_obj_set_size(sl, w, 8);
  lv_slider_set_range(sl, 5, 255);
  lv_obj_set_style_bg_color(sl, lv_color_hex(C_TRACK), LV_PART_MAIN);
  lv_obj_set_style_bg_color(sl, lv_color_hex(accent), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(sl, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
  lv_obj_set_style_pad_all(sl, 6, LV_PART_KNOB);
  lv_obj_set_style_bg_color(sl, lv_color_hex(C_DIM), (lv_style_selector_t)LV_PART_INDICATOR | LV_STATE_DISABLED);
  lv_obj_set_style_bg_opa(sl, LV_OPA_40, (lv_style_selector_t)LV_PART_KNOB | LV_STATE_DISABLED);
  // A finger is wider than the 8 px track.
  lv_obj_set_ext_click_area(sl, 16);
  return sl;
}

void onScreenSlider(lv_event_t* e) {
  const lv_event_code_t code = lv_event_get_code(e);
  if (code == LV_EVENT_VALUE_CHANGED) {
    screenLevelRef() = (uint8_t)lv_slider_get_value(s_qp.screenSlider);
    lv_label_set_text_fmt(s_qp.screenVal, "%d%%", (screenLevelRef() * 100 + 127) / 255);
    refreshBacklightControl();
    qpMarkStale();
  } else if (code == LV_EVENT_RELEASED) {
    saveSettings();
  }
}

void onLightSlider(lv_event_t* e) {
  if (!ledUsable()) return;
  const lv_event_code_t code = lv_event_get_code(e);
  const uint8_t v = (uint8_t)lv_slider_get_value(s_qp.lightSlider);
  if (code == LV_EVENT_VALUE_CHANGED) {
    previewLed(true, ledSettings.pin, v);
    lv_label_set_text_fmt(s_qp.lightVal, "%d%%", (v * 100 + 127) / 255);
    qpMarkStale();
  } else if (code == LV_EVENT_RELEASED) {
    // By day a linked LED is set through its HA entity; the night level stays local.
    if (s_cfg.ledEntity.length() && !ledNightActive()) {
      if (!ledToHa(v)) deckToastShow("Home Assistant is offline", 1800);
      clearLedPreview();
      qpSyncValues();
      return;
    }
    lightLevelRef() = v;
    if (!ledNightActive()) ledSetHaLevel(LED_HA_NONE);  // drops a level set over MQTT
    saveSettings();
    clearLedPreview();
  }
}

void onScreenOff(lv_event_t*) {
  hidePanelNow();
  setManualDisplayOff(true);  // any touch wakes it again
}

void onNight(lv_event_t*) {
  setManualNight(lv_obj_has_state(s_qp.nightBtn, LV_STATE_CHECKED));
  updateBacklightControl();  // apply now so the sliders show the right level
  qpSyncValues();
}

void onScrim(lv_event_t*) { closePanelAnimated(); }

void onHeaderBtn(lv_event_t*) { setHeader(lv_obj_has_state(s_qp.headerBtn, LV_STATE_CHECKED)); }
void onEditBtn(lv_event_t*) { edOpen(sh.active); }
void onHomeBtn(lv_event_t*) {
  hidePanelNow();
  if (s_count && s_pages[0].def) goToPage(s_pages[0].def->id);
}
void onFrameBtn(lv_event_t*) {
  hidePanelNow();
  s_frameShortcut = true;  // wait until release is observed by the touch task
}
void qpServiceShortcut() {
  if (!s_frameShortcut || touchIsDown()) return;
  s_frameShortcut = false;
  if (getScreenState() == SCREEN_DECK && !frameActive() && !s_ed.root &&
      !s_modalCard && !s_qp.open && compMode() == COMP_NONE) {
    if (!deckFrameCommand("enter")) deckToastShow("Photo frame unavailable", 1800);
  }
}

lv_obj_t* qpButton(lv_obj_t* parent, int x, int y, int w, const char* text, bool checkable) {
  lv_obj_t* b = lv_button_create(parent);
  lv_obj_set_pos(b, x, y);
  lv_obj_set_size(b, w, 40);
  lv_obj_set_style_radius(b, 14, 0);
  lv_obj_set_style_shadow_width(b, 0, 0);
  lv_obj_set_style_bg_color(b, lv_color_hex(C_BUTTON), 0);
  lv_obj_set_style_bg_color(b, lv_color_hex(0x927DFF), LV_STATE_CHECKED);
  lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT), 0);
  lv_obj_set_style_text_color(b, lv_color_hex(C_TEXT_ON), LV_STATE_CHECKED);
  if (checkable) lv_obj_add_flag(b, LV_OBJ_FLAG_CHECKABLE);
  lv_obj_t* l = lv_label_create(b);
  lv_label_set_text(l, text);
  lv_obj_center(l);
  return b;
}

// Keep the original button and event target. Missing icon packs fall back
// to a readable caption; checked colours continue to inherit from the button.
static lv_obj_t* qpIconButton(lv_obj_t* parent, int x, int y, int w,
                             const char* mdi, const char* caption, const char* fallback,
                             bool checkable, bool stacked, int iconPx, int textPx) {
  lv_obj_t* b = qpButton(parent, x, y, w, "", checkable);
  lv_obj_t* icon = lv_obj_get_child(b, 0);
  const bool haveIcon = qpSetMdi(icon, mdi, iconPx);
  lv_obj_set_style_pad_all(b, 2, 0);
  lv_obj_set_style_pad_row(b, 2, 0);
  lv_obj_set_style_pad_column(b, 4, 0);
  lv_obj_set_flex_flow(b, stacked ? LV_FLEX_FLOW_COLUMN : LV_FLEX_FLOW_ROW);
  lv_obj_set_flex_align(b, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
  if (!haveIcon) {
    lv_obj_set_style_text_font(icon, deckTextFont(textPx), 0);
    lv_label_set_text(icon, caption && *caption ? caption : fallback);
    lv_obj_set_style_max_width(icon, std::max(1, w - 4), 0);
    lv_label_set_long_mode(icon, LV_LABEL_LONG_MODE_DOTS);
  } else if (caption && *caption) {
    auto* text = lv_label_create(b);
    lv_obj_set_style_text_font(text, deckTextFont(textPx), 0);
    lv_label_set_text(text, caption);
    lv_obj_set_style_max_width(text, std::max(1, w - 4 - (stacked ? 0 : iconPx + 4)), 0);
    lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_remove_flag(text, LV_OBJ_FLAG_CLICKABLE);
  }
  return b;
}

// --- Frosted glass: the card and the quick panel -------------------------------------
// Glass theme: they show the screen under them, blurred much harder than the
// tiles and lightly tinted, so they stand out from the page.
constexpr int FROST_BLUR = 7;   // px at half resolution
constexpr int FROST_TINT = 40;  // % of C_PANEL over the blur

// LVGL renders straight into one of two frame buffers and swaps on flush, so
// the one it is not drawing into holds the last complete frame.
const uint16_t* lastFrame() {
  const lv_draw_buf_t* act = lv_display_get_buf_active(s_disp);
  const uint16_t* b0 = panelLvBuffer(0);
  return act && act->data == (const uint8_t*)b0 ? panelLvBuffer(1) : b0;
}

// One frosted copy, worked on by both cores (panelShare) in three steps.
struct Frost {
  const uint16_t* fb;
  int sw, shgt, x, y, w, h, rad, hw, hh;
  uint8_t* plane[3];
  uint8_t* scratch[3];  // per blur plane, then per half of the upscale
  lv_draw_buf_t* out;
};

// Half resolution: cheaper, and the same blur radius reaches twice as far.
void frostDown(void* ctx, int lo, int hi) {
  const Frost& f = *(const Frost*)ctx;
  for (int j = lo; j < hi; j++) {
    const uint16_t* r0 = f.fb + constrain(f.y + 2 * j, 0, f.shgt - 1) * f.sw;
    const uint16_t* r1 = f.fb + constrain(f.y + 2 * j + 1, 0, f.shgt - 1) * f.sw;
    const size_t o = (size_t)j * f.hw;
    for (int i = 0; i < f.hw; i++) {
      const int p0 = constrain(f.x + 2 * i, 0, f.sw - 1), p1 = constrain(f.x + 2 * i + 1, 0, f.sw - 1);
      const uint16_t a = r0[p0], b = r0[p1], c = r1[p0], d = r1[p1];
      f.plane[0][o + i] = (uint8_t)(((a >> 11) + (b >> 11) + (c >> 11) + (d >> 11)) * 255 / 124);
      f.plane[1][o + i] = (uint8_t)(((a >> 5 & 63) + (b >> 5 & 63) + (c >> 5 & 63) + (d >> 5 & 63)) * 255 / 252);
      f.plane[2][o + i] = (uint8_t)(((a & 31) + (b & 31) + (c & 31) + (d & 31)) * 255 / 124);
    }
  }
}

void frostBlur(void* ctx, int lo, int hi) {
  const Frost& f = *(const Frost*)ctx;
  for (int k = lo; k < hi; k++) wallBlurPlane(f.plane[k], f.scratch[k], f.hw, f.hh, FROST_BLUR);
}

// Rows lo..hi: tinted, dithered, corners cut by alpha.
void frostUp(void* ctx, int lo, int hi) {
  const Frost& f = *(const Frost*)ctx;
  const int w = f.w, h = f.h, hw = f.hw, hh = f.hh, rad = f.rad;
  // Tint and blur in 1/1600: the bilinear sum is in 16ths.
  const int tint[3] = {(int)(C_PANEL >> 16 & 0xFF) * FROST_TINT * 16, (int)(C_PANEL >> 8 & 0xFF) * FROST_TINT * 16,
                       (int)(C_PANEL & 0xFF) * FROST_TINT * 16};
  const uint32_t stride = f.out->header.stride;
  uint8_t* alpha = f.out->data + stride * h;  // RGB565A8: the A8 plane follows, half the stride
  // Bilinear between the half-resolution samples (centres at 2i + 0.5), in
  // quarters. A plane row interpolated across serves four output rows.
  uint16_t* scratch = (uint16_t*)f.scratch[lo ? 1 : 0];
  uint16_t* across[2] = {scratch, scratch + 3 * w};
  int rowOf[2] = {-1, -1};
  auto fill = [&](uint16_t* d, int j) {
    for (int k = 0; k < 3; k++) {
      const uint8_t* q = f.plane[k] + (size_t)j * hw;
      for (int xx = 0; xx < w; xx++) {
        const int fx = constrain(2 * xx - 1, 0, 4 * (hw - 1));
        const int i0 = fx >> 2, wx = fx & 3;
        d[k * w + xx] = (uint16_t)(q[i0] * (4 - wx) + q[std::min(i0 + 1, hw - 1)] * wx);
      }
    }
  };
  for (int yy = lo; yy < hi; yy++) {
    uint16_t* row = (uint16_t*)(f.out->data + yy * stride);
    uint8_t* arow = alpha + yy * (stride / 2);
    const int fy = constrain(2 * yy - 1, 0, 4 * (hh - 1));
    const int j0 = fy >> 2, j1 = std::min(j0 + 1, hh - 1), wy = fy & 3;
    if (rowOf[0] != j0 && rowOf[1] == j0) {
      std::swap(across[0], across[1]);
      std::swap(rowOf[0], rowOf[1]);
    }
    if (rowOf[0] != j0) fill(across[0], rowOf[0] = j0);
    if (rowOf[1] != j1) fill(across[1], rowOf[1] = j1);
    const uint16_t* a0 = across[0];
    const uint16_t* a1 = across[1];
    for (int xx = 0; xx < w; xx++) {
      int c[3];
      for (int k = 0; k < 3; k++)
        c[k] = ((a0[k * w + xx] * (4 - wy) + a1[k * w + xx] * wy) * (100 - FROST_TINT) + tint[k]) / 1600;
      row[xx] = wallDither565(c[0], c[1], c[2], f.x + xx, f.y + yy);
    }
    memset(arow, 255, w);
    const float cy = std::max(0.0f, std::max((float)rad - ((float)yy + 0.5f), (float)yy + 0.5f - (float)(h - rad)));
    if (cy <= 0) continue;
    for (int xx = 0; xx < w; xx++) {
      if (xx == rad && w - rad > xx) xx = w - rad;  // only the corners
      const float cx = std::max(0.0f, std::max((float)rad - ((float)xx + 0.5f), (float)xx + 0.5f - (float)(w - rad)));
      if (cx <= 0) continue;
      const float cov = (float)rad + 0.5f - sqrtf(cx * cx + cy * cy);
      arow[xx] = cov >= 1 ? 255 : cov <= 0 ? 0 : (uint8_t)(cov * 255);
    }
  }
}

// The last frame under (x, y, w, h), blurred and tinted, with corners of
// radius rad cut by alpha (a background image ignores the radius). Pixels off
// the screen repeat its edge. RGB565A8; nullptr when PSRAM is short.
lv_draw_buf_t* frostedCopy(int x, int y, int w, int h, int rad) {
  Frost f = {lastFrame(), logicalW(), logicalH(), x, y, w, h, rad, (w + 1) / 2, (h + 1) / 2};
  const size_t hn = (size_t)f.hw * f.hh, sn = std::max(hn, (size_t)w * 12);
  uint8_t* pl = (uint8_t*)heap_caps_malloc(hn * 3 + sn * 3, MALLOC_CAP_SPIRAM);
  f.out = pl ? lv_draw_buf_create(w, h, LV_COLOR_FORMAT_RGB565A8, 0) : nullptr;
  if (!f.out) {
    heap_caps_free(pl);
    return nullptr;
  }
  for (int k = 0; k < 3; k++) {
    f.plane[k] = pl + k * hn;
    f.scratch[k] = pl + 3 * hn + k * sn;
  }
  panelShare(frostDown, &f, f.hh, 16);
  panelShare(frostBlur, &f, 3, 1);
  panelShare(frostUp, &f, h, (h + 1) / 2);
  heap_caps_free(pl);
  return f.out;
}

void frostStyle(lv_obj_t* o, lv_draw_buf_t* glass) {
  lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
  lv_obj_set_style_bg_image_src(o, glass, 0);
  lv_obj_set_style_border_width(o, 1, 0);
  lv_obj_set_style_border_color(o, lv_color_white(), 0);
  lv_obj_set_style_border_opa(o, LV_OPA_30, 0);
}

// Frost the panel from the page under its open place. Only while the page
// alone is on screen; it is re-frosted when the panel goes stale.
void qpFrost() {
  if (!themeUsesWallpaper(s_theme) || themeUsesModernLayout(s_theme) || !s_qp.box || s_qp.open || modalShown()) return;
  lv_draw_buf_t* g = frostedCopy(0, -QP_LIP, logicalW(), s_qpHeight + QP_LIP, 20);
  if (!g) return;
  frostStyle(s_qp.box, g);
  if (s_qp.glass) lv_draw_buf_destroy(s_qp.glass);
  s_qp.glass = g;
}

void buildQuickPanel() {
  const int w = logicalW(), h = logicalH();
  const bool cinematic = themeUsesModernLayout(s_theme);
  const bool large = std::min(w, h) >= 800;
  const bool wide = large && w >= 1000;
  s_qpHeight = cinematic ? (large ? (wide ? 332 : 400) : (w >= 400 ? 276 : 320)) : 196;
  s_qpHeight = std::min(s_qpHeight, h - 12);
  lv_obj_t* top = lv_layer_top();

  s_qp.scrim = lv_obj_create(top);
  lv_obj_remove_style_all(s_qp.scrim);
  lv_obj_set_size(s_qp.scrim, w, h);
  lv_obj_set_style_bg_color(s_qp.scrim, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(s_qp.scrim, LV_OPA_50, 0);  // = the compositor's 50 % dim
  lv_obj_add_flag(s_qp.scrim, LV_OBJ_FLAG_HIDDEN);
  lv_obj_add_event_cb(s_qp.scrim, onScrim, LV_EVENT_CLICKED, nullptr);

  lv_obj_t* box = lv_obj_create(top);
  s_qp.box = box;
  lv_obj_remove_style_all(box);
  lv_obj_set_size(box, w, s_qpHeight + QP_LIP);
  lv_obj_set_pos(box, 0, -(s_qpHeight + QP_LIP + 8));  // parked above the screen
  lv_obj_set_style_bg_color(box, lv_color_hex(C_PANEL), 0);
  lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(box, 20, 0);
  lv_obj_set_style_text_color(box, lv_color_hex(C_TEXT), 0);
  lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
  // Taps on the panel background must not fall through to the scrim.
  lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);

  const lv_font_t* panelFont = large ? deckTextFont(20) : deckTextFont(14);
  const int lineHeight = lv_font_get_line_height(panelFont);
  lv_obj_set_style_text_font(box, panelFont, 0);
  const int y0 = QP_LIP;
  if (cinematic) {
    if (large && themeUsesGlassMode(s_theme)) lv_obj_set_style_bg_opa(box, LV_OPA_80, 0);
    const int pad = large ? 22 : 12, gap = large ? 12 : 7;
    const int titleH = large ? 40 : 26;
    const int statusY = y0 + pad + titleH;
    const int statusH = large ? 76 : 48;
    const int statusCols = wide || w >= 400 ? 4 : 2;
    const int statusRows = 4 / statusCols;
    const int statusW = (w - 2 * pad - (statusCols - 1) * gap) / statusCols;
    const int controlsY = statusY + statusRows * (statusH + gap) + gap;
    const int controlsH = wide ? 78 : large ? 102 : 66;
    const int buttonY = controlsY + controlsH + gap;
    const int buttonCols = large && w >= 400 ? 6 : 3;
    const int buttonRows = 6 / buttonCols;
    const int buttonH = std::min(large ? 64 : 38,
        (s_qpHeight + QP_LIP - buttonY - 14 - (buttonRows - 1) * gap) / buttonRows);
    auto label = [&](lv_obj_t* p, const char* str, int x, int y, int width,
                     const lv_font_t* font, uint32_t color) {
      auto* l = lv_label_create(p);
      lv_label_set_text(l, str);
      lv_obj_set_style_text_font(l, font, 0);
      lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
      lv_obj_set_pos(l, x, y);
      lv_obj_set_width(l, width);
      lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
      return l;
    };
    auto surface = [&](int x, int y, int width, int height) {
      auto* c = lv_obj_create(box);
      lv_obj_remove_style_all(c);
      lv_obj_set_pos(c, x, y);
      lv_obj_set_size(c, width, height);
      lv_obj_remove_flag(c, (lv_obj_flag_t)(LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE));
      lv_obj_set_style_bg_color(c, lv_color_hex(modernColour(0x192E50)), 0);
      lv_obj_set_style_bg_opa(c, themeUsesGlassMode(s_theme) ? LV_OPA_70 : LV_OPA_COVER, 0);
      lv_obj_set_style_radius(c, large ? 15 : 9, 0);
      return c;
    };
    label(box, "Quick settings", pad, y0 + pad, w / 2,
          large ? deckTextFont(28) : deckTextFont(20), C_TEXT);
    auto* close = qpIconButton(box, w - pad - (large ? 44 : 30), y0 + pad - 4,
                                large ? 44 : 30, "mdi:close", "", "X", false, false,
                                large ? 20 : 14, 12);
    lv_obj_set_height(close, large ? 36 : 26);
    lv_obj_set_style_bg_opa(close, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(close, onScrim, LV_EVENT_CLICKED, nullptr);
    auto* alerts = qpButton(box, w-pad-(large?44:30)-(large?126:94), y0+pad-4, large?114:86, "Alerts", false);
    lv_obj_set_height(alerts,large?36:26);
    lv_obj_set_style_text_font(lv_obj_get_child(alerts,0),large?deckTextFont(20):deckTextFont(12),0);
    lv_obj_add_event_cb(alerts, [](lv_event_t*) { hidePanelNow(); notificationRequestHistory(); }, LV_EVENT_SHORT_CLICKED,nullptr);
    const char* captions[] = {"Wi-Fi", "Home Assistant", "IP address", "Firmware"};
    lv_obj_t* cards[4];
    for (int i = 0; i < 4; ++i) {
      auto* c = surface(pad + (i % statusCols) * (statusW + gap),
                        statusY + (i / statusCols) * (statusH + gap), statusW, statusH);
      cards[i] = c;
      const int inset = large ? 12 : 7;
      // Status value must be child zero: setChip updates it in place.
      label(c, "", inset, large ? 34 : 23, statusW - 2 * inset,
            large ? deckTextFont(20) : deckTextFont(12), C_TEXT);
      const int iconPx = large ? 20 : 14;
      auto* caption = label(c, !large && statusCols == 4 && i == 1 ? "HA" : captions[i], inset, large ? 10 : 5,
            statusW - 2 * inset - (i == 0 ? iconPx + 4 : 0),
            large ? deckTextFont(14) : deckTextFont(12), C_DIM);
      lv_obj_set_height(caption, lv_font_get_line_height(large ? deckTextFont(14) : deckTextFont(12)));
      if (i == 0) {
        s_wifiIcon = lv_label_create(c);
        if (qpSetMdi(s_wifiIcon, "mdi:wifi", iconPx))
          lv_obj_align(s_wifiIcon, LV_ALIGN_TOP_RIGHT, -inset, large ? 10 : 5);
        else {
          lv_obj_add_flag(s_wifiIcon, LV_OBJ_FLAG_HIDDEN);
          lv_obj_set_width(caption, statusW - 2 * inset);
        }
      }
    }
    s_qp.wifi = cards[0]; s_qp.ha = cards[1]; s_qp.ip = cards[2];
    lv_label_set_text_fmt(lv_obj_get_child(cards[3], 0), "v%s", FW_VERSION);
    const int controlW = (w - 2 * pad - gap) / 2;
    for (int i = 0; i < 2; ++i) {
      auto* c = surface(pad + i * (controlW + gap), controlsY, controlW, controlsH);
      const int inset = large ? 16 : 10, valueW = large ? 60 : 38;
      auto* name = label(c, "", inset, large ? 10 : 5, controlW - 2 * inset - valueW,
                         large ? deckTextFont(20) : deckTextFont(12), C_TEXT);
      auto* value = label(c, "", controlW - inset - valueW, large ? 10 : 5, valueW,
                          large ? deckTextFont(20) : deckTextFont(12), modernColour(0x89BFFF));
      lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_RIGHT, 0);
      auto* slider = qpSlider(c, inset, controlsH - (large ? 28 : 20),
                              controlW - 2 * inset, modernColour(0x5197FF));
      lv_obj_set_height(slider, large ? 12 : 8);
      lv_obj_set_style_pad_all(slider, large ? 9 : 5, LV_PART_KNOB);
      if (!i) {
        s_qp.screenLbl = name; s_qp.screenVal = value; s_qp.screenSlider = slider;
        lv_obj_add_event_cb(slider, onScreenSlider, LV_EVENT_VALUE_CHANGED, nullptr);
        lv_obj_add_event_cb(slider, onScreenSlider, LV_EVENT_RELEASED, nullptr);
      } else {
        s_qp.lightLbl = name; s_qp.lightVal = value; s_qp.lightSlider = slider;
        lv_slider_set_range(slider, 0, 255);
        lv_obj_add_event_cb(slider, onLightSlider, LV_EVENT_VALUE_CHANGED, nullptr);
        lv_obj_add_event_cb(slider, onLightSlider, LV_EVENT_RELEASED, nullptr);
      }
    }
    const char* names[] = {"Screen off", "Night", "Photo frame", "Home", "Top bar", "Edit"};
    const char* symbols[] = {"mdi:power", "mdi:weather-night", "mdi:image",
                            "mdi:home", "mdi:arrow-up", "mdi:pencil"};
    lv_event_cb_t callbacks[] = {onScreenOff, onNight, onFrameBtn, onHomeBtn, onHeaderBtn, onEditBtn};
    const int bw = (w - 2 * pad - (buttonCols - 1) * gap) / buttonCols;
    for (int i = 0; i < 6; ++i) {
      const bool toggle = i == 1 || i == 4;
      auto* b = qpIconButton(box, pad + (i % buttonCols) * (bw + gap),
                              buttonY + (i / buttonCols) * (buttonH + gap), bw,
                              symbols[i], names[i], names[i], toggle, large,
                              large ? 20 : 14, large ? 20 : 12);
      lv_obj_set_height(b, buttonH);
      lv_obj_set_style_radius(b, large ? 14 : 9, 0);
      lv_obj_set_style_bg_color(b, lv_color_hex(modernColour(0x28588D)), LV_STATE_CHECKED);
      if (i == 1) s_qp.nightBtn = b;
      if (i == 4) {
        s_qp.headerBtn = b;
        if (s_header) lv_obj_add_state(b, LV_STATE_CHECKED);
      }
      lv_obj_add_event_cb(b, callbacks[i], toggle ? LV_EVENT_VALUE_CHANGED : LV_EVENT_CLICKED, nullptr);
    }
  } else {
  lv_obj_t* chips = lv_obj_create(box);
  lv_obj_remove_style_all(chips);
  const int statusWidth = w - 2 * QP_CHIP_INSET;
  // Cap chips to two per row on compact panels, or four on the larger screen.
  const int columns = large ? 4 : 2;
  const int chipTextWidth = (statusWidth - (columns - 1) * QP_CHIP_GAP) / columns -
                           2 * QP_CHIP_PAD_X;
  lv_obj_set_pos(chips, QP_CHIP_INSET, y0 + 10);
  lv_obj_set_size(chips, statusWidth, LV_SIZE_CONTENT);
  lv_obj_set_flex_flow(chips, LV_FLEX_FLOW_ROW_WRAP);
  lv_obj_set_style_pad_column(chips, QP_CHIP_GAP, 0);
  lv_obj_set_style_pad_row(chips, QP_CHIP_GAP, 0);
  lv_obj_remove_flag(chips, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
  const int wifiPx = large ? 20 : 14;
  s_qp.wifi = qpChip(chips, std::max(1, chipTextWidth - wifiPx - 4));
  lv_obj_set_flex_flow(s_qp.wifi, LV_FLEX_FLOW_ROW_REVERSE);
  lv_obj_set_flex_align(s_qp.wifi, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(s_qp.wifi, 4, 0);
  s_wifiIcon = lv_label_create(s_qp.wifi);
  if (!qpSetMdi(s_wifiIcon, "mdi:wifi", wifiPx)) {
    lv_obj_set_style_text_font(s_wifiIcon, deckTextFont(12), 0);
    lv_label_set_text(s_wifiIcon, "Wi");
  }
  s_qp.ha = qpChip(chips, chipTextWidth);
  s_qp.ip = qpChip(chips, chipTextWidth);
  lv_obj_t* versionChip = qpChip(chips, chipTextWidth);
  lv_obj_t* versionText = lv_obj_get_child(versionChip, 0);
  lv_label_set_text_fmt(versionText, "v%s", FW_VERSION);
  lv_obj_set_style_text_color(versionText, lv_color_hex(C_CLOCK), 0);

  lv_obj_t* controls = lv_obj_create(box);
  lv_obj_remove_style_all(controls);
  lv_obj_remove_flag(controls, (lv_obj_flag_t)(LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE));
  lv_obj_set_size(controls, w, LV_SIZE_CONTENT);
  lv_obj_set_y(controls, QP_LIP + 46);
  lv_obj_add_event_cb(chips, [](lv_event_t* e) {
    lv_obj_t* status = lv_event_get_target_obj(e);
    lv_obj_t* rows = static_cast<lv_obj_t*>(lv_event_get_user_data(e));
    lv_obj_set_y(rows, QP_LIP + 16 + lv_obj_get_height(status));
  }, LV_EVENT_SIZE_CHANGED, controls);

  // The inset above the first slider keeps its full touch area in the container.
  const int screenY = 8, lightY = 44, buttonY = 78;
  const int labelW = large ? 152 : 108, valW = large ? 68 : 46;
  const int trackOffset = (lineHeight - 8) / 2;
  const auto sizeLabel = [lineHeight](lv_obj_t* label, int width, bool value) {
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(label, width, lineHeight);
    if (value) lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
  };
  const int slX = 16 + labelW, slW = w - slX - valW - 22;
  s_qp.screenLbl = lv_label_create(controls);
  lv_obj_set_pos(s_qp.screenLbl, 16, screenY);
  sizeLabel(s_qp.screenLbl, labelW - 8, false);
  s_qp.screenSlider = qpSlider(controls, slX, screenY + trackOffset, slW, C_SCREEN_ACCENT);
  s_qp.screenVal = lv_label_create(controls);
  lv_obj_set_pos(s_qp.screenVal, w - valW - 10, screenY);
  sizeLabel(s_qp.screenVal, valW, true);
  lv_obj_add_event_cb(s_qp.screenSlider, onScreenSlider, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(s_qp.screenSlider, onScreenSlider, LV_EVENT_RELEASED, nullptr);

  s_qp.lightLbl = lv_label_create(controls);
  lv_label_set_text(s_qp.lightLbl, "Light");
  lv_obj_set_pos(s_qp.lightLbl, 16, lightY);
  sizeLabel(s_qp.lightLbl, labelW - 8, false);
  s_qp.lightSlider = qpSlider(controls, slX, lightY + trackOffset, slW, C_LIGHT_ACCENT);
  lv_slider_set_range(s_qp.lightSlider, 0, 255);  // 0 = LED off (or the HA entity off)
  s_qp.lightVal = lv_label_create(controls);
  lv_obj_set_pos(s_qp.lightVal, w - valW - 10, lightY);
  sizeLabel(s_qp.lightVal, valW, true);
  lv_obj_add_event_cb(s_qp.lightSlider, onLightSlider, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(s_qp.lightSlider, onLightSlider, LV_EVENT_RELEASED, nullptr);

  // Four buttons; on a portrait screen they carry only their symbols.
  const int bw = (w - 16 * 2 - 3 * 10) / 4;
  const bool wide = w >= 400;
  const int iconPx = large ? 20 : 14;
  const int textPx = large ? 20 : 14;
  lv_obj_t* off = qpIconButton(controls, 16, buttonY, bw, "mdi:power", wide ? "Off" : "", "Off", false, false, iconPx, textPx);
  lv_obj_add_event_cb(off, onScreenOff, LV_EVENT_CLICKED, nullptr);
  s_qp.nightBtn = qpIconButton(controls, 16 + bw + 10, buttonY, bw, "mdi:weather-night", wide ? "Night" : "", "Night", true, false, iconPx, textPx);
  lv_obj_add_event_cb(s_qp.nightBtn, onNight, LV_EVENT_VALUE_CHANGED, nullptr);
  s_qp.headerBtn = qpIconButton(controls, 16 + 2 * (bw + 10), buttonY, bw, "mdi:arrow-up", wide ? "Top bar" : "", "Bar", true, false, iconPx, textPx);
  if (s_header) lv_obj_add_state(s_qp.headerBtn, LV_STATE_CHECKED);
  lv_obj_add_event_cb(s_qp.headerBtn, onHeaderBtn, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_t* edit = qpIconButton(controls, 16 + 3 * (bw + 10), buttonY, bw, "mdi:pencil", wide ? "Edit" : "", "Edit", false, false, iconPx, textPx);
  lv_obj_add_event_cb(edit, onEditBtn, LV_EVENT_CLICKED, nullptr);

  }
  lv_obj_t* grip = lv_obj_create(box);
  lv_obj_remove_style_all(grip);
  lv_obj_set_size(grip, 36, 4);
  lv_obj_set_style_bg_color(grip, lv_color_hex(C_DIM), 0);
  lv_obj_set_style_bg_opa(grip, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(grip, 2, 0);
  lv_obj_align(grip, LV_ALIGN_BOTTOM_MID, 0, -7);

  // On the memory-constrained P4, cinematic uses live panel rendering
  // instead of another large, continuously refreshed RGB565 snapshot.
#if defined(BOARD_IS_JC8012P4A1C)
  if (!cinematic)
#endif
    s_qp.snap = lv_draw_buf_create(w, s_qpHeight + QP_LIP, LV_COLOR_FORMAT_RGB565, 0);
  s_qp.stale = s_qp.snap != nullptr;
  s_qp.open = false;
  qpUpdateStatus(true);
  qpSyncValues();
}

void destroyQuickPanel() {
  s_frameShortcut = false;
  if (s_qp.scrim) lv_obj_delete(s_qp.scrim);
  if (s_qp.box) lv_obj_delete(s_qp.box);
  if (s_qp.snap) lv_draw_buf_destroy(s_qp.snap);
  if (s_qp.glass) lv_draw_buf_destroy(s_qp.glass);
  s_qp = {};
  s_wifiIcon = nullptr;
  portENTER_CRITICAL(&s_mux);
  sh.panelOpen = false;
  sh.panelValid = false;
  portEXIT_CRITICAL(&s_mux);
}

// Put LVGL in the open or closed state the compositor just animated to.
void showPanel(bool open) {
  if (!s_qp.box) return;
  if (open && !quickPanelPinAccess()) return;
  s_qp.open = open;
  if (open) {
    lv_obj_set_y(s_qp.box, -QP_LIP);
    lv_obj_remove_flag(s_qp.scrim, LV_OBJ_FLAG_HIDDEN);
    qpUpdateStatus(true);
    qpSyncValues();
    // Closing slides the panel off the page image, so make it current.
    markPageStale(sh.active);
  } else {
    lv_obj_set_y(s_qp.box, -(s_qpHeight + QP_LIP + 8));
    lv_obj_add_flag(s_qp.scrim, LV_OBJ_FLAG_HIDDEN);
  }
  portENTER_CRITICAL(&s_mux);
  sh.panelOpen = open;
  portEXIT_CRITICAL(&s_mux);
  s_gen++;
}

void hidePanelNow() {
  if (s_qp.open) showPanel(false);
}

void refreshPanelSnapshot() {
  if (!s_qp.box || !s_qp.snap || !s_qp.stale) return;
  qpFrost();
  portENTER_CRITICAL(&s_mux);
  const bool owned = sh.owned;
  if (!owned) sh.panelBusy = true;
  portEXIT_CRITICAL(&s_mux);
  if (owned) return;
  const uint32_t t0 = micros();
  lv_snapshot_reshape_draw_buf(s_qp.box, s_qp.snap);
  const bool ok = lv_snapshot_take_to_draw_buf(s_qp.box, LV_COLOR_FORMAT_RGB565, s_qp.snap) == LV_RESULT_OK;
  const uint32_t dt = micros() - t0;
  if (dt > s_snapUsMax) s_snapUsMax = dt;
  const uint16_t stride = (uint16_t)(s_qp.snap->header.stride / 2);
  portENTER_CRITICAL(&s_mux);
  sh.panelBusy = false;
  sh.panelValid = ok;
  if (ok) {
    sh.panelSrc = {(const uint16_t*)s_qp.snap->data + QP_LIP * stride, stride, true, (uint16_t)s_qpHeight};
  }
  portEXIT_CRITICAL(&s_mux);
  s_qp.stale = !ok;
  s_lastSnapMs = millis();
}

void closePanelAnimated() {
  if (!s_qp.open) return;
  Src panel, page;
  int so, ph;
  if (uiTryBeginPanel(false, panel, page, so, ph)) {
    if (compBeginPanel(panel, page, so)) {
      compRelease(0, 200, -1);
      return;
    }
    releaseSwipe();
  }
  showPanel(false);  // images not ready: close without the slide
}

}  // namespace deckui
