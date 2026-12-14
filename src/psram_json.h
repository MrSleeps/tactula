// ArduinoJson allocator backed by PSRAM. Documents grow in small blocks, and
// blocks under 4 KB land in internal RAM, which WiFi needs to stay alive.
#ifndef PSRAM_JSON_H
#define PSRAM_JSON_H

#include <ArduinoJson.h>
#include <esp_heap_caps.h>

inline ArduinoJson::Allocator* psramJson() {
  struct Allocator : ArduinoJson::Allocator {
    void* allocate(size_t n) override { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); }
    void deallocate(void* p) override { heap_caps_free(p); }
    void* reallocate(void* p, size_t n) override { return heap_caps_realloc(p, n, MALLOC_CAP_SPIRAM); }
  };
  static Allocator allocator;
  return &allocator;
}

// Guition diagnostic: explicitly use internal 8-bit RAM, rather than malloc()
// (which may place large allocations in external RAM). No PSRAM fallback.
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
inline ArduinoJson::Allocator* extensionEnvelopeJson() {
  struct Allocator : ArduinoJson::Allocator {
    static constexpr uint32_t caps() { return MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT; }
    void* allocate(size_t n) override { return heap_caps_malloc(n, caps()); }
    void deallocate(void* p) override { heap_caps_free(p); }
    void* reallocate(void* p, size_t n) override { return heap_caps_realloc(p, n, caps()); }
  };
  static Allocator allocator;
  return &allocator;
}
#else
inline ArduinoJson::Allocator* extensionEnvelopeJson() { return psramJson(); }
#endif

#endif  // PSRAM_JSON_H
