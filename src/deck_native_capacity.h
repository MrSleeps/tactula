#pragma once
#include <stddef.h>

namespace deck {
// Both production P4 board definitions include BOARD_IS_JC8012P4A1C.
// Keep the S3 limit unchanged; storage and memory limits are independent.
#if defined(BOARD_IS_JC8012P4A1C) || defined(BOARD_IS_WAVESHARE_7B)
constexpr size_t NATIVE_MODULE_CAPACITY = 16;
#else
constexpr size_t NATIVE_MODULE_CAPACITY = 8;
#endif

// Replacements do not consume another installed slot, including when an
// older firmware is inspecting an inventory above its supported capacity.
constexpr bool nativeInstallSlotAvailable(bool replacing, size_t installed) {
  return replacing || installed < NATIVE_MODULE_CAPACITY;
}

// Extra P4 instances must not consume all internal RAM, even when PSRAM is
// plentiful. Preserve the existing first-eight-module behavior. These are
// conservative admission thresholds, not a guarantee of future heap usage.
constexpr size_t NATIVE_EXTRA_INTERNAL_RESERVE = 64u * 1024u;
constexpr size_t NATIVE_EXTRA_INTERNAL_LARGEST = 16u * 1024u;
constexpr bool nativeExtraStartHeadroom(size_t running, size_t freeBytes, size_t largestBlock) {
  return NATIVE_MODULE_CAPACITY <= 8 || running < 8 ||
    (freeBytes >= NATIVE_EXTRA_INTERNAL_RESERVE && largestBlock >= NATIVE_EXTRA_INTERNAL_LARGEST);
}
}
