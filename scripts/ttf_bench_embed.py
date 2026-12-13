"""Embed the full LVGL 9.5.0 Montserrat Medium text font and optional icon subset.

The source font is SIL OFL 1.1; its Git blob identity is verified. A local
LVGL dependency is preferred; a verified download is the fallback.
"""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import urllib.request

FONT_NAME = "Montserrat-Medium.ttf"
FONT_BLOB = "6e079f6984098cc53f68a24390936a73a6dcd944"
FONT_URL = ("https://raw.githubusercontent.com/lvgl/lvgl/v9.5.0/"
            "scripts/built_in_font/" + FONT_NAME)
ICON_NAME = "FontAwesome5-Solid+Brands+Regular.woff"
ICON_BLOB = "791b4101398bdd5b8ff606d2628c38a0876727eb"
ICON_URL = ("https://raw.githubusercontent.com/lvgl/lvgl/v9.5.0/"
            "scripts/built_in_font/" + ICON_NAME)
# Exact unique Unicode points in the four original generated bitmap fonts.
ICON_UNICODES = "U+F001,U+F008,U+F00B,U+F00C,U+F00D,U+F011,U+F013,U+F015,U+F019,U+F01C,U+F021,U+F026,U+F027,U+F028,U+F03E,U+F043,U+F048,U+F04B,U+F04C,U+F04D,U+F051,U+F052,U+F053,U+F054,U+F067,U+F068,U+F06E,U+F070,U+F071,U+F074,U+F077,U+F078,U+F079,U+F07B,U+F093,U+F095,U+F0C4,U+F0C5,U+F0C7,U+F0C9,U+F0E0,U+F0E7,U+F0EA,U+F0F3,U+F11C,U+F124,U+F15B,U+F1EB,U+F240,U+F241,U+F242,U+F243,U+F244,U+F287,U+F293,U+F2ED,U+F304,U+F55A,U+F7C2,U+F8A2"


def git_blob(data):
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def source_font(env, output, name=FONT_NAME, blob=FONT_BLOB, url=FONT_URL):
    local = Path(env.subst("$PROJECT_LIBDEPS_DIR")) / env.subst("$PIOENV")
    candidates = [output / name,
                  local / "lvgl" / "scripts" / "built_in_font" / name]
    for path in candidates:
        if path.is_file():
            data = path.read_bytes()
            if git_blob(data) == blob:
                return data
    print("ttf_bench: downloading pinned LVGL " + name, flush=True)
    with urllib.request.urlopen(url, timeout=30) as response:
        data = response.read(512 * 1024)
    if git_blob(data) != blob:
        raise RuntimeError("ttf_bench: unexpected source font hash")
    return data


def subset_command(env):
    # SCons may run under a different interpreter or modify sys.path.
    # Probe independent Python processes rather than the SCons import state.
    home = Path.home()
    pio = shutil.which("pio")
    platformio_python = env.subst("$PYTHONEXE")
    candidates = [
        os.environ.get("TACTULA_FONTTOOLS_PYTHON"),
        str(home / ".venvs" / "platformio" / "bin" / "python"),
        str(Path(pio).parent / "python") if pio else None,
        platformio_python if platformio_python and "$" not in platformio_python else None,
        sys.executable,
        shutil.which("python3"),
        "/usr/bin/python3",
    ]
    seen = set()
    print("ttf_bench: SCons Python=%s home=%s" % (sys.executable, home), flush=True)
    for python in candidates:
        if not python or python in seen:
            continue
        seen.add(python)
        try:
            probe = subprocess.run(
                [python, "-I", "-c", "import fontTools; print(fontTools.__version__)"],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                timeout=15, check=False,
            )
        except (OSError, subprocess.TimeoutExpired) as exc:
            print("ttf_bench: Python probe %s: %s" % (python, exc), flush=True)
            continue
        if probe.returncode == 0:
            print("ttf_bench: using %s (FontTools %s)" %
                  (python, probe.stdout.strip()), flush=True)
            return [python, "-I", "-m", "fontTools.subset"]
        print("ttf_bench: Python probe %s failed: %s" %
              (python, probe.stderr.strip()), flush=True)
    for command in (shutil.which("pyftsubset"), "/usr/bin/pyftsubset"):
        if command and Path(command).is_file():
            try:
                probe = subprocess.run([command, "--help"], stdout=subprocess.DEVNULL,
                                       stderr=subprocess.PIPE, timeout=15)
                if probe.returncode == 0:
                    print("ttf_bench: using %s" % command, flush=True)
                    return [command]
            except (OSError, subprocess.TimeoutExpired):
                pass
    raise RuntimeError(
        "ttf_bench: no working FontTools interpreter found; see Python probes above. "
        "Set TACTULA_FONTTOOLS_PYTHON to the absolute path of a Python with fonttools, "
        "or TACTULA_TTF_BENCH=0 for the comparison build."
    )


def embed_icon_font(env, output, command):
    data = source_font(env, output, ICON_NAME, ICON_BLOB, ICON_URL)
    source = output / ICON_NAME
    if not source.exists() or source.read_bytes() != data:
        source.write_bytes(data)
    subset = output / "FontAwesome5-subset.ttf"
    # FontTools defaults to an unwrapped sfnt output (no WOFF flavor).
    subprocess.run(command + [
        str(source), "--output-file=" + str(subset),
        "--unicodes=" + ICON_UNICODES, "--no-ignore-missing-unicodes",
        "--layout-features=", "--no-hinting",
        "--name-IDs=0,1,2,3,4,5,6,13,14", "--no-recalc-timestamp",
    ], check=True, timeout=60)
    payload = subset.read_bytes()
    if payload[:4] not in (b"\x00\x01\x00\x00", b"OTTO") or len(payload) >= len(data):
        raise RuntimeError("ttf_bench: invalid Font Awesome sfnt subset")
    lines = [
        "// Generated from LVGL 9.5.0 Font Awesome 5 Free (SIL OFL 1.1).",
        "#pragma once", "#include <stdint.h>",
        "alignas(4) static const uint8_t kIconTtf[] = {",
    ]
    for i in range(0, len(payload), 24):
        lines.append("  " + ",".join("0x%02x" % b for b in payload[i:i+24]) + ",")
    lines.extend(["};", ""])
    header = output / "tactula_icon_ttf_data.h"
    content = "\n".join(lines)
    if not header.exists() or header.read_text(encoding="utf-8") != content:
        header.write_text(content, encoding="utf-8")
    print("ttf_bench: Font Awesome 60 symbols %d -> %d bytes" %
          (len(data), len(payload)), flush=True)


def configure(env):
    if env.subst("$PIOENV") not in ("jc3248w535_tactula", "jc8012p4a1c_tactula",
                                    "s3_module_experiment", "jc8012p4a1c_bambu",
                                 "waveshare_esp32p4_7b_tactula"):
        return
    value = os.environ.get("TACTULA_TTF_BENCH", "1").strip()
    if value == "0":
        print("ttf_bench: disabled; bitmap-only comparison build", flush=True)
        return
    if value != "1":
        raise ValueError("TACTULA_TTF_BENCH must be 0 or 1")
    output = Path(env.subst("$BUILD_DIR")) / "ttf_bench"
    output.mkdir(parents=True, exist_ok=True)
    data = source_font(env, output)
    source = output / FONT_NAME
    if not source.exists() or source.read_bytes() != data:
        source.write_bytes(data)
    # Keep the original cmap and glyphs for user text and module metadata.
    # The source has already been checked against the pinned Git blob.
    payload = data
    lines = [
        "// Generated from LVGL 9.5.0 Montserrat Medium (SIL OFL 1.1).",
        "#pragma once", "#include <stdint.h>",
        "alignas(4) static const uint8_t kBenchTtf[] = {",
    ]
    for i in range(0, len(payload), 24):
        lines.append("  " + ",".join("0x%02x" % b for b in payload[i:i+24]) + ",")
    lines.extend(["};", ""])
    header = output / "tactula_ttf_bench_data.h"
    content = "\n".join(lines)
    if not header.exists() or header.read_text(encoding="utf-8") != content:
        header.write_text(content, encoding="utf-8")
    print("ttf_bench: embedded full text font %d bytes" % len(payload), flush=True)
    env.Append(CPPPATH=[str(output)], CPPDEFINES=[("TACTULA_TTF_BENCH", 1)])
    ui = os.environ.get("TACTULA_TTF_UI", "1").strip()
    if ui not in ("0", "1"):
        raise ValueError("TACTULA_TTF_UI must be 0 or 1")
    if ui == "1":
        env.Append(CPPDEFINES=[("TACTULA_TTF_UI", 1)])
        icons = os.environ.get("TACTULA_TTF_ICONS", "1").strip()
        if icons not in ("0", "1"):
            raise ValueError("TACTULA_TTF_ICONS must be 0 or 1")
        if icons == "1":
            embed_icon_font(env, output, subset_command(env))
            env.Append(CPPDEFINES=[("TACTULA_TTF_ICONS", 1)])
        trim = os.environ.get("TACTULA_TTF_TRIM", "1").strip()
        if trim not in ("0", "1"):
            raise ValueError("TACTULA_TTF_TRIM must be 0 or 1")
        if trim == "1":
            env.Append(CPPDEFINES=[("TACTULA_TTF_TRIM", 1)])
            icon_trim = os.environ.get("TACTULA_TTF_ICONS_TRIM", "1").strip()
            if icon_trim not in ("0", "1"):
                raise ValueError("TACTULA_TTF_ICONS_TRIM must be 0 or 1")
            if icons == "1" and icon_trim == "1":
                env.Append(CPPDEFINES=[("TACTULA_TTF_ICONS_TRIM", 1)])
                print("ttf_bench: scalable text and symbols, only 14px bitmap recovery retained", flush=True)
            else:
                print("ttf_bench: live TTF, compact symbol fonts, 14px bitmap recovery", flush=True)
        else:
            print("ttf_bench: live TTF, all original bitmap fonts retained", flush=True)
    else:
        print("ttf_bench: diagnostic-only glyph benchmark", flush=True)


Import("env")  # noqa: F821 - PlatformIO/SCons
configure(env)
