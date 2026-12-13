#include "firmware_board_id.h"
#include "config.h"

// ESP-IDF places the custom descriptor directly after esp_app_desc_t.
// The linker's -u flag retains this even with section garbage collection.
extern "C" const firmwareBoard::Descriptor tactula_board_descriptor
    __attribute__((section(".rodata_custom_desc"), used, aligned(4))) = {
        "TACTULA-BOARD-1", BOARD_VARIANT
    };
