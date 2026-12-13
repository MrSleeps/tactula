#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

// ESP-IDF image layout: image header (24), first segment header (8),
// app descriptor (256), then .rodata_custom_desc.
namespace firmwareBoard {
constexpr size_t descriptorOffset = 288;
struct Descriptor {
  char magic[16];
  char variant[24];
};
static_assert(sizeof(Descriptor) == 40, "Firmware board descriptor layout changed");
constexpr char magic[16] = "TACTULA-BOARD-1";
constexpr size_t prefixSize = descriptorOffset + sizeof(Descriptor);

inline const char* mismatch(const uint8_t* prefix, size_t size, const char* expected) {
  if (size < prefixSize) return "Firmware board header missing or incomplete";
  Descriptor incoming{};
  memcpy(&incoming, prefix + descriptorOffset, sizeof(incoming));
  if (memcmp(incoming.magic, magic, sizeof(magic)) != 0)
    return "Firmware has no Tactula board identity; use a board-identified build";
  const char* actual = nullptr;
  for (const char* known : {"jc3248w535", "jc8012p4a1c", "waveshare_7b"}) {
    char padded[24] = {};
    memcpy(padded, known, strlen(known));
    if (memcmp(incoming.variant, padded, sizeof(padded)) == 0) {
      actual = known;
      break;
    }
  }
  if (!actual) return "Firmware has an unknown Tactula board identity";
  if (strcmp(actual, expected) == 0) return nullptr;
  if (strcmp(actual, "waveshare_7b") == 0)
    return "Wrong board: this image is for Waveshare 7B";
  if (strcmp(actual, "jc8012p4a1c") == 0)
    return "Wrong board: this image is for Guition 10.1-inch P4";
  return "Wrong board: this image is for Guition 3.5-inch S3";
}
}
