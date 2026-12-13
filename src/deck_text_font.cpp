#if defined(TACTULA_TTF_UI) && TACTULA_TTF_UI
#include "deck_text_font.h"
#include "debug_log.h"
#include "tactula_ttf_bench_data.h"
#if defined(TACTULA_TTF_ICONS) && TACTULA_TTF_ICONS
#include "tactula_icon_ttf_data.h"
#endif
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <initializer_list>

namespace deckui {
namespace {
constexpr uint32_t kSizes[] = {12, 14, 20, 28, 40};
constexpr size_t kCount = sizeof(kSizes) / sizeof(kSizes[0]);
#if defined(BOARD_IS_JC8012P4A1C)
constexpr size_t kExtraLimit = 16;
#else
constexpr size_t kExtraLimit = 4;
#endif
constexpr size_t kCache = 32;
constexpr uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t kExternal = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
lv_font_t* fonts[kCount]{};
#if defined(TACTULA_TTF_ICONS) && TACTULA_TTF_ICONS
constexpr size_t kIconCache = 16;
lv_font_t* iconFonts[kCount]{};
bool iconsReady = false;
#endif
struct Extra { uint32_t px; lv_font_t* font; };
Extra extras[kExtraLimit]{};
bool ready = false;
bool attempted = false;

bool enoughHeap() {
  return heap_caps_get_free_size(kInternal) >= 32 * 1024 &&
         heap_caps_get_largest_free_block(kInternal) >= 8 * 1024 &&
         heap_caps_get_free_size(kExternal) >= 512 * 1024 &&
         heap_caps_get_largest_free_block(kExternal) >= 64 * 1024;
}

const lv_font_t* nearestBitmap(uint32_t px) {
  uint32_t nearest = kSizes[0];
  uint32_t distance = px > nearest ? px - nearest : nearest - px;
  for (uint32_t s : kSizes) {
    const uint32_t d = px > s ? px - s : s - px;
    if (d < distance) { distance = d; nearest = s; }
  }
  return deckBitmapTextFont(nearest);
}

lv_font_t* makeFont(uint32_t px, const lv_font_t* fallback) {
  if (!enoughHeap()) return nullptr;
  lv_font_t* f = lv_tiny_ttf_create_data_ex(kBenchTtf, sizeof(kBenchTtf),
      px, LV_FONT_KERNING_NORMAL, kCache);
  if (!f) return nullptr;
  // Preserve the available bitmap recovery symbols and missing text glyphs.
  f->fallback = fallback;
  return f;
}
#if defined(TACTULA_TTF_ICONS) && TACTULA_TTF_ICONS
lv_font_t* makeIconFont(uint32_t px, const lv_font_t* fallback) {
  if (!enoughHeap()) return nullptr;
  lv_font_t* f = lv_tiny_ttf_create_data_ex(kIconTtf, sizeof(kIconTtf),
      px, LV_FONT_KERNING_NONE, kIconCache);
  if (!f) return nullptr;
  // Check representative real symbol glyphs directly, before assigning
  // a fallback. A missing or placeholder glyph must not pass the trial.
  for (uint32_t cp : {0xF001u, 0xF00Cu, 0xF0C9u, 0xF8A2u}) {
    lv_font_glyph_dsc_t glyph{};
    if (!f->get_glyph_dsc(f, &glyph, cp, 0) || glyph.is_placeholder ||
        !glyph.box_w || !glyph.box_h) {
      lv_tiny_ttf_destroy(f);
      return nullptr;
    }
  }
  f->fallback = fallback;
  return f;
}

void initIconFonts() {
  const size_t i0 = heap_caps_get_free_size(kInternal);
  const size_t p0 = heap_caps_get_free_size(kExternal);
  const int64_t start = esp_timer_get_time();
  // Retain the text->bitmap recovery chain if any icon size fails.
  // No already-created UI object can observe a partial change.
  for (size_t i = 0; i < kCount; ++i) {
    iconFonts[i] = makeIconFont(kSizes[i], deckBitmapTextFont(kSizes[i]));
    if (!iconFonts[i]) {
      for (auto& f : iconFonts) {
        if (f) lv_tiny_ttf_destroy(f);
        f = nullptr;
      }
      debugSerial.printf("TTF icons fallback: init failed px=%u; bitmap recovery active\n",
                         (unsigned)kSizes[i]);
      return;
    }
    debugSerial.printf("TTF icons px=%u line_height=%d baseline=%d cache=%u\n",
        (unsigned)kSizes[i], (int)iconFonts[i]->line_height,
        (int)iconFonts[i]->base_line, (unsigned)kIconCache);
  }
  for (size_t i = 0; i < kCount; ++i) fonts[i]->fallback = iconFonts[i];
  iconsReady = true;
  debugSerial.printf("TTF icons active bytes=%u init_us=%lld internal_delta=%ld psram_delta=%ld\n",
      (unsigned)sizeof(kIconTtf), (long long)(esp_timer_get_time()-start),
      (long)i0-(long)heap_caps_get_free_size(kInternal),
      (long)p0-(long)heap_caps_get_free_size(kExternal));
}
#endif
}

void deckTextFontInit() {
  if (attempted) return;
  attempted = true;
  const int64_t start = esp_timer_get_time();
  const size_t i0 = heap_caps_get_free_size(kInternal);
  const size_t p0 = heap_caps_get_free_size(kExternal);
  // Create every shared size before publishing any pointers. On failure,
  // fall back atomically; never change fonts under already-created objects.
  for (size_t i = 0; i < kCount; ++i) {
    const lv_font_t* b = deckBitmapTextFont(kSizes[i]);
    fonts[i] = makeFont(kSizes[i], b);
    if (!fonts[i]) {
      for (auto& f : fonts) {
        if (f) lv_tiny_ttf_destroy(f);
        f = nullptr;
      }
      debugSerial.printf("TTF UI fallback: init failed px=%u; bitmap recovery enabled\n",
                         (unsigned)kSizes[i]);
      return;
    }
    debugSerial.printf("TTF UI px=%u line_height=%d bitmap_line_height=%d baseline=%d bitmap_baseline=%d cache=%u\n",
        (unsigned)kSizes[i], (int)fonts[i]->line_height, (int)b->line_height,
        (int)fonts[i]->base_line, (int)b->base_line, (unsigned)kCache);
  }
  ready = true;
  debugSerial.printf("TTF UI active bytes=%u init_us=%lld internal_delta=%ld psram_delta=%ld extra_limit=%u\n",
      (unsigned)sizeof(kBenchTtf), (long long)(esp_timer_get_time() - start),
      (long)i0 - (long)heap_caps_get_free_size(kInternal),
      (long)p0 - (long)heap_caps_get_free_size(kExternal), (unsigned)kExtraLimit);
#if defined(TACTULA_TTF_ICONS) && TACTULA_TTF_ICONS
  initIconFonts();
#endif
}

const lv_font_t* deckTextFont(uint32_t px) {
  for (size_t i = 0; i < kCount; ++i) {
    if (px == kSizes[i]) return ready ? fonts[i] : deckBitmapTextFont(px);
  }
  return nullptr;
}

const lv_font_t* deckTextFontExtension(uint32_t px) {
  if (const lv_font_t* f = deckTextFont(px)) return f;
  if (px < 8 || px > 72) return nullptr;
  // Keep a usable themed font even when a new size cannot be allocated.
  const lv_font_t* fallback = nullptr;
  uint32_t distance = UINT32_MAX;
  for (uint32_t size : kSizes) {
    const uint32_t d = size > px ? size - px : px - size;
    if (d < distance) { distance = d; fallback = deckTextFont(size); }
  }
  for (const auto& e : extras) {
    const uint32_t d = e.px > px ? e.px - px : px - e.px;
    if (e.font && d < distance) { distance = d; fallback = e.font; }
  }
  if (!ready) return fallback;
  for (const auto& e : extras) {
    if (e.font && e.px == px) return e.font;
  }
  for (auto& e : extras) {
    if (e.font) continue;
    // Never evict a font that LVGL or an extension may still reference.
    // Missing symbols in non-standard sizes use the closest bitmap size.
    lv_font_t* f = makeFont(px, nearestBitmap(px));
    if (!f) return fallback;
    #if defined(TACTULA_TTF_ICONS) && TACTULA_TTF_ICONS
    if (iconsReady) {
      // The shared font instances and any extra fallback are boot-lifetime.
      if (lv_font_t* icon = makeIconFont(px, nearestBitmap(px))) f->fallback = icon;
    }
    #endif
    e = {px, f};
    debugSerial.printf("TTF UI extension px=%u cache=%u internal_free=%u psram_free=%u\n",
        (unsigned)px, (unsigned)kCache,
        (unsigned)heap_caps_get_free_size(kInternal),
        (unsigned)heap_caps_get_free_size(kExternal));
    return f;
  }
  return fallback;
}
}
#endif
