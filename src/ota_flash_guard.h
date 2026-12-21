#pragma once

// Only Waveshare live reload needs to serialize flash operations with writes
// to its actively scanned framebuffer. Other boards keep the same call path.
#if defined(BOARD_IS_WAVESHARE_7B)
#include "p4_board.h"
#endif

namespace otaFlash {
class Guard {
#if defined(BOARD_IS_WAVESHARE_7B)
    const bool locked = p4Board::lockOtaFlash();
#endif
public:
    Guard() = default;
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
    ~Guard() {
#if defined(BOARD_IS_WAVESHARE_7B)
        if (locked) p4Board::unlockOtaFlash();
#endif
    }
};

// Scope only the synchronous SDK/Update call, not HTTP, hashing, progress
// drawing or restart. RAII releases the gate on every return/error path.
template<class Fn> auto run(Fn fn) -> decltype(fn()) {
    Guard guard;
    return fn();
}
}
