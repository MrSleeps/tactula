#pragma once
#include "firmware_board_id.h"
#include "config.h"
#include <esp_app_format.h>
#include <esp_app_desc.h>

namespace firmwareBoard {
static_assert(sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) +
              sizeof(esp_app_desc_t) == descriptorOffset, "ESP image layout changed");

// Validate the actual image bytes, not its filename or a browser parameter.
inline const char* validate(const uint8_t* prefix, size_t size) {
  if (size < sizeof(esp_image_header_t))
    return "Firmware image header missing or incomplete";
  esp_image_header_t header{};
  memcpy(&header, prefix, sizeof(header));
  if (header.magic != ESP_IMAGE_HEADER_MAGIC)
    return "Use an OTA application .bin, not a full/factory image";
#if defined(BOARD_IS_JC8012P4A1C)
  constexpr auto expectedChip = ESP_CHIP_ID_ESP32P4;
#else
  constexpr auto expectedChip = ESP_CHIP_ID_ESP32S3;
#endif
  if (header.chip_id != expectedChip)
    return "Firmware is for a different board (ESP32-S3 vs ESP32-P4)";
  return mismatch(prefix, size, BOARD_VARIANT);
}
}
