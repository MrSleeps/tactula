"""Keep the cache-safe P4 SDK matched to the Guition board's C6 firmware."""

from pathlib import Path
import shutil

import yaml

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
template = Path(env.PioPlatform().get_dir()) / "builder" / "build_lib"
sdk_project = project / ".dummy"
if not sdk_project.exists():
    shutil.copytree(template, sdk_project)

manifest = sdk_project / "idf_component.yml"
original = (manifest if manifest.exists() else template / manifest.name).read_text(encoding="utf-8")
config = yaml.safe_load(original)
dependencies = config.setdefault("dependencies", {})
# The temporary SDK component constrains Arduino's wider ranges without
# removing the components (which would also remove their installed headers).
# Match the Arduino 3.3.13 prebuilt package's hosted headers (2.13.1)
# and Wi-Fi Remote 1.6.5, which includes the IDF 5.5.6 wifi_init_config_t
# stack-size member. HybridCompile replaces archives, not dependency headers.
# This builds the P4 host only; it does not update the installed C6 firmware.
pins = {"espressif/esp_hosted": "2.13.1", "espressif/esp_wifi_remote": "1.6.5"}
if any(dependencies.get(name) != version for name, version in pins.items()):
    dependencies.update(pins)
    manifest.write_text(yaml.safe_dump(config, sort_keys=False), encoding="utf-8")
    print("[P4] SDK manifest pins ESP-Hosted 2.13.1 and Wi-Fi Remote 1.6.5")
