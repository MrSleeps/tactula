# Tactula firmware variants (v3)

Tactula 3.0 uses a single core firmware for each supported board. Install compatible extensions for Bambu, climate, media and other specialist features instead of choosing a separate firmware edition.

| Hardware | PlatformIO environment | Image suffix (before `-full.bin` or `-ota.bin`) |
| --- | --- | --- |
| Guition JC3248W535 (ESP32-S3) | `jc3248w535_tactula` | `s3-jc3248w535` |
| Guition JC8012P4A1C (ESP32-P4) | `jc8012p4a1c_tactula` | `p4-jc8012p4a1c` |
| Waveshare ESP32-P4-WIFI6-Touch-LCD-7B | `waveshare_esp32p4_7b_tactula` | `p4-waveshare_7b` |

## Firmware downloads and installation

Use the [firmware installer](https://firmware.mrsleeps.uk/tactula/) or [official releases](https://github.com/MrSleeps/tactula/releases). For v3, canonical filenames are `tactula-v<version>-<board suffix>-full.bin` and `tactula-v<version>-<board suffix>-ota.bin`, with `MANIFEST.json` and `SHA256SUMS.txt`. The mirror retains the older compatibility names for existing updaters.

For a supported existing installation, only use the board-matched OTA image via Maintenance → Firmware update. Never upload the full USB image through OTA.

For a new S3 installation, the full image is for USB flashing at address `0x0`. Follow the installer for the exact board. **Guition P4 USB flashing is different:** its GSL3680 touch firmware is stored in NVS at `0x9000–0xDFFF`; do not erase flash or write a full image over that region. Use a matching existing partition layout and OTA where possible. Do not use the Guition procedure on the Waveshare.

Back up configuration and microSD contents before upgrading. See [v3 installation](docs/V3_GUIDE.md#2-install-or-upgrade) and [SD migration](docs/SD_STORAGE_MIGRATION.md).

Older firmware editions remain documented in the [v2.0.0 reference](https://github.com/MrSleeps/tactula/blob/v2.0.0/FIRMWARE_VARIANTS.md).
