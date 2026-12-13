#if defined(TACTULA_TTF_BENCH) && TACTULA_TTF_BENCH && !defined(TACTULA_TTF_UI)
#include "deck_ttf_bench.h"
#include "debug_log.h"
#include "tactula_ttf_bench_data.h"
#include <Arduino.h>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <lvgl.h>

namespace {
constexpr int kSizes[] = {12, 14, 20, 28, 40};
constexpr size_t kCount = sizeof(kSizes) / sizeof(kSizes[0]);
constexpr size_t kCaches[] = {16, 32, 64};
constexpr size_t kRounds = sizeof(kCaches) / sizeof(kCaches[0]);
size_t roundIndex = 0;
lv_draw_buf_t* scratch = nullptr;
const lv_font_t* const kBitmap[] = {&deck_font_12, &deck_font_14, &deck_font_20, &deck_font_28, &lv_font_montserrat_40};
constexpr uint32_t kInternal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
constexpr uint32_t kExternal = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
// Identical ASCII sample supported by all existing bitmap sizes.
// 24 distinct glyphs deliberately exceed the 16-entry cache.
constexpr uint32_t kSample[] = {
    '0','1','2','3','4','5','6','7','8','9',':','.', '-', '%',
    'H','o','m','e','C','k','A','W','i','F'
};
lv_font_t* fonts[kCount] = {};
size_t stage = 0;
bool scheduled = false;
struct Heap {
  size_t internal, external, ilargest, elargest;
};
Heap baseline{}, lowest{};
Heap heap() {
  return {heap_caps_get_free_size(kInternal),
          heap_caps_get_free_size(kExternal),
          heap_caps_get_largest_free_block(kInternal),
          heap_caps_get_largest_free_block(kExternal)};
}
void observe() {
  Heap h = heap();
  if (h.internal < lowest.internal) lowest.internal = h.internal;
  if (h.external < lowest.external) lowest.external = h.external;
  if (h.ilargest < lowest.ilargest) lowest.ilargest = h.ilargest;
  if (h.elargest < lowest.elargest) lowest.elargest = h.elargest;
}
bool enough() {
  Heap h = heap();
  return h.internal >= 24 * 1024 && h.ilargest >= 8 * 1024 &&
         h.external >= 256 * 1024 && h.elargest >= 64 * 1024;
}
long used(size_t start, size_t now) {
  return (long)start - (long)now;
}
void report(const char* phase, int size = 0) {
  observe();
  Heap h = heap();
  debugSerial.printf(
      "TTF BENCH %s cache=%u px=%d internal_free=%u internal_delta=%ld internal_largest=%u "
      "psram_free=%u psram_delta=%ld psram_largest=%u\n",
      phase, (unsigned)kCaches[roundIndex], size, (unsigned)h.internal, used(baseline.internal, h.internal),
      (unsigned)h.ilargest, (unsigned)h.external, used(baseline.external, h.external),
      (unsigned)h.elargest);
}
struct Pass { unsigned ok = 0, failed = 0; int64_t us = 0; bool aborted = false; };
bool glyph(const lv_font_t* font, bool bitmap, uint32_t cp, uint32_t next) {
  lv_font_glyph_dsc_t dsc{};
  if (!lv_font_get_glyph_dsc(font, &dsc, cp, next) || dsc.is_placeholder) return false;
  if (!dsc.box_w || !dsc.box_h) return true;
  lv_draw_buf_t* buf = nullptr;
  if (bitmap) {
    // Bitmap decoder writes expanded A8 pixels into the caller's scratch
    // buffer; Tiny TTF returns its own cached draw buffer.
    buf = lv_draw_buf_reshape(scratch, LV_COLOR_FORMAT_A8, dsc.box_w, dsc.box_h, LV_STRIDE_AUTO);
    if (!buf) return false;
  }
  const void* pixels = lv_font_get_glyph_bitmap(&dsc, buf);
  lv_font_glyph_release_draw_data(&dsc);
  return pixels != nullptr;
}
Pass run(const lv_font_t* font, bool bitmap, bool stress) {
  Pass p;
  const size_t count = stress ? 94 : sizeof(kSample) / sizeof(kSample[0]);
  // Check heap outside the timed intervals. Small batches bound the amount
  // of allocation work between guard checks, without timing heap walks.
  for (size_t base = 0; base < count; base += 8) {
    if (!enough()) { p.aborted = true; break; }
    const size_t end = min(base + 8, count);
    const int64_t start = esp_timer_get_time();
    for (size_t i = base; i < end; ++i) {
      const uint32_t cp = stress ? (uint32_t)(0x21 + i) : kSample[i];
      const uint32_t next = i + 1 == count ? 0 :
          stress ? (uint32_t)(0x22 + i) : kSample[i + 1];
      if (glyph(font, bitmap, cp, next)) ++p.ok;
      else ++p.failed;
    }
    p.us += esp_timer_get_time() - start;
    observe();
  }
  return p;
}
void printPass(const char* phase, int size, const Pass& p) {
  debugSerial.printf("TTF BENCH %s cache=%u px=%d time_us=%lld glyphs=%u failed=%u aborted=%u\n",
      phase, (unsigned)kCaches[roundIndex], size, (long long)p.us, p.ok, p.failed, (unsigned)p.aborted);
  report(phase, size);
}
void releaseFonts() {
  for (auto& font : fonts) {
    if (font) lv_tiny_ttf_destroy(font);
    font = nullptr;
  }
  if (scratch) lv_draw_buf_destroy(scratch);
  scratch = nullptr;
}
void finish(lv_timer_t* timer, const char* reason) {
  debugSerial.printf("TTF BENCH finish=%s cache=%u peak_sampled_internal_delta=%ld "
      "peak_sampled_psram_delta=%ld min_internal_largest=%u min_psram_largest=%u\n",
      reason, (unsigned)kCaches[roundIndex], used(baseline.internal, lowest.internal),
      used(baseline.external, lowest.external), (unsigned)lowest.ilargest,
      (unsigned)lowest.elargest);
  releaseFonts();
  report("released");
  if (!strcmp(reason, "complete") && roundIndex + 1 < kRounds) {
    ++roundIndex;
    stage = 0;
    lv_timer_set_period(timer, 1000);
  } else {
    lv_timer_delete(timer);
  }
}

void step(lv_timer_t* timer) {
  if (stage == 0) {
    baseline = lowest = heap();
    debugSerial.printf("TTF BENCH v2 begin font_bytes=%u cache_per_size=%u sizes=5 "
        "kerning=normal (bitmap UI unchanged)\n",
        (unsigned)sizeof(kBenchTtf), (unsigned)kCaches[roundIndex]);
    report("baseline");
    if (!enough()) { finish(timer, "insufficient_heap"); return; }
    for (size_t i = 0; i < kCount; ++i) {
      if (!enough()) { finish(timer, "heap_guard"); return; }
      fonts[i] = lv_tiny_ttf_create_data_ex(kBenchTtf, sizeof(kBenchTtf),
          kSizes[i], LV_FONT_KERNING_NORMAL, kCaches[roundIndex]);
      if (!fonts[i]) { finish(timer, "font_create_failed"); return; }
      report("created", kSizes[i]);
    }
    scratch = lv_draw_buf_create_ex(lv_draw_buf_get_font_handlers(), 64, 64, LV_COLOR_FORMAT_A8, LV_STRIDE_AUTO);
    if (!scratch) { finish(timer, "scratch_create_failed"); return; }
    report("scratch_created");
    ++stage;
    lv_timer_set_period(timer, 150);
    return;
  }
  const size_t i = stage - 1;
  if (i >= kCount) { finish(timer, "complete"); return; }
  if (!enough()) { finish(timer, "heap_guard"); return; }
  if (roundIndex == 0) {
    Pass bitmap = run(kBitmap[i], true, false);
    printPass("bitmap", kSizes[i], bitmap);
    if (bitmap.aborted) { finish(timer, "heap_guard"); return; }
  }
  Pass cold = run(fonts[i], false, false);
  printPass("cold", kSizes[i], cold);
  if (cold.aborted) { finish(timer, "heap_guard"); return; }
  Pass warm = run(fonts[i], false, false);
  printPass("warm", kSizes[i], warm);
  if (warm.aborted) { finish(timer, "heap_guard"); return; }
  // Traverse more glyphs than cache capacity to expose eviction and
  // retained memory; all earlier font instances stay alive until cleanup.
  Pass stress = run(fonts[i], false, true);
  printPass("churn", kSizes[i], stress);
  if (stress.aborted) { finish(timer, "heap_guard"); return; }
  ++stage;
}
}  // namespace

void deckTtfBenchSchedule() {
  if (scheduled) return;
  scheduled = true;
  if (!lv_timer_create(step, 30000, nullptr))
    debugSerial.printf("TTF BENCH unable to schedule\n");
}
#endif
