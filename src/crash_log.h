#ifndef CRASH_LOG_H
#define CRASH_LOG_H

#include <Arduino.h>

// Last panic: reason, PC, backtrace, ELF SHA-256 and available RISC-V
// exception registers captured by the panic hook. Kept in RTC memory
// across reboot, then archived to LittleFS during normal startup.

// Early in setup(): recover a fresh record and install the hook.
void crashLogBegin();
// Called before display initialization; no flash writes from panic context.
void crashLogStorageBegin();
// "" when no panic has been recorded.
const String& lastCrash();
// Fixed-size Guition-only RTC ring; no file/NVS writes in the trace path.
// No secrets: stage, module ID, byte offset and core only.
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
void extensionCrashTrace(const char* stage, const char* id = "", uint32_t detail = 0);
const String& lastExtensionCrashTrace();
#else
inline void extensionCrashTrace(const char*, const char* = "", uint32_t = 0) {}
#endif

#endif  // CRASH_LOG_H
