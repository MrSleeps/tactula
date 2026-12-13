#pragma once
#include <lvgl.h>
#include <stdint.h>

namespace deckui {
// Preserve the exact existing font pointers on non-experimental builds.
inline const lv_font_t* deckBitmapTextFont(uint32_t px) {
  switch (px) {
    case 12: return &deck_font_12;
    case 14: return &deck_font_14;
    case 20: return &deck_font_20;
    case 28: return &deck_font_28;
    case 40: return &lv_font_montserrat_40;
    default: return nullptr;
  }
}

#if defined(TACTULA_TTF_UI) && TACTULA_TTF_UI
// LVGL owner thread only; initialise once, before creating any UI objects.
// Returned pointers remain valid for the entire firmware session.
void deckTextFontInit();
const lv_font_t* deckTextFont(uint32_t px);
const lv_font_t* deckTextFontExtension(uint32_t px);
#else
inline const lv_font_t* deckTextFont(uint32_t px) {
  return deckBitmapTextFont(px);
}
#endif
}
