#pragma once
#include <stddef.h>
#include <stdint.h>

namespace deck {
#if defined(BOARD_IS_JC8012P4A1C) || defined(BOARD_IS_WAVESHARE_7B)
constexpr int MAX_DECK_PAGES = 32;
#else
constexpr int MAX_DECK_PAGES = 16;
#endif
constexpr size_t LEGACY_DECK_PAGES = 8;
constexpr bool expandedDeck(size_t count) { return count > LEGACY_DECK_PAGES; }
// The active page and at most four gesture neighbours need full-size buffers.
constexpr bool pageCacheContains(int page, int active, int left, int right, int above, int below) {
  return page >= 0 && (page == active || page == left || page == right || page == above || page == below);
}
// MQTT's streaming matcher uses one bit per page. Avoid shifting by 32.
constexpr uint32_t pageMatchMask(size_t count) {
  return count >= 32 ? UINT32_MAX : (uint32_t(1) << count) - 1;
}
static_assert(MAX_DECK_PAGES <= 32, "MQTT streaming page matcher supports 32 pages");
}
