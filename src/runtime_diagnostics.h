#pragma once
#include <stdint.h>

// Boot-lifetime diagnostics; safe to read from the MQTT worker.
uint32_t heapAllocationFailureCount();
// Debug-only snapshots outside the failed-allocation hook; safe on worker tasks.
void logDmaHeap(const char* phase, const char* detail = nullptr);
const char* resetReasonName();

#include <stddef.h>
#include <esp_memory_utils.h>

// Requested payload bytes of live, directly owned buffers. This is not a
// heap walk: allocator metadata, driver overhead and untracked allocations
// remain in the unattributed remainder. Only the UI/loop owner collects it.
struct MemoryBytes {
  size_t internal = 0;
  size_t psram = 0;
  void add(const void* ptr, size_t bytes) {
    if (!ptr) return;
    if (esp_ptr_external_ram(ptr)) psram += bytes;
    else if (esp_ptr_internal(ptr)) internal += bytes;
  }
};
enum MemoryGroup : unsigned {
  MemoryLvgl, MemoryScanout, MemoryStaging, MemoryBounce,
  MemoryWallpaperSharp, MemoryWallpaperBlur, MemoryPageSnapshots,
  MemoryGlass, MemoryQuickPanel, MemoryPhotoFrame, MemoryGroupCount
};
struct MemoryBreakdown {
  MemoryBytes groups[MemoryGroupCount]{};
};
namespace deck {
void panelMemoryBreakdown(MemoryBreakdown& out);
void wallMemoryBreakdown(MemoryBreakdown& out);
}
namespace deckui {
void uiMemoryBreakdown(MemoryBreakdown& out);
void frameMemoryBreakdown(MemoryBreakdown& out);
}
