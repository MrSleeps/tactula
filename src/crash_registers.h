#pragma once
#include <stdint.h>

// Fixed-size, append-only part of the RTC panic record. Zero valid means
// that this architecture/exception did not provide a readable saved frame.
struct CrashRegisters {
  uint32_t valid;
  uint32_t mepc, mcause, mtval, mstatus;
  uint32_t ra, sp, a0, a4, a5;
};

#if defined(CONFIG_IDF_TARGET_ARCH_RISCV) && CONFIG_IDF_TARGET_ARCH_RISCV
#include <esp_private/panic_internal.h>
#include <esp_memory_utils.h>
#include <riscv/rvruntime-frames.h>

// IDF records g_exc_frames[core] before calling esp_panic_handler, which
// invokes Arduino's callback. Read the saved trap frame, not live CSRs in
// the callback (those could already describe a different trap).
inline void captureCrashRegisters(CrashRegisters& out, int core) {
  out.valid = 0;
  if (core < 0 || core >= SOC_CPU_CORES_NUM) return;
  const void* ptr = g_exc_frames[core];
  const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
  if (!start || start % alignof(RvExcFrame) || start > UINTPTR_MAX - sizeof(RvExcFrame)) return;
  const void* end = reinterpret_cast<const void*>(start + sizeof(RvExcFrame) - 1);
  // The normal Arduino RISC-V backtrace already reads this exception frame
  // before invoking us. Still reject missing, misaligned or out-of-RAM
  // pointers, and ensure the full frame is in the same accessible RAM region.
  if (!(esp_ptr_in_dram(ptr) && esp_ptr_in_dram(end)) &&
      !(esp_ptr_external_ram(ptr) && esp_ptr_external_ram(end))) return;
  const volatile auto* frame = static_cast<const volatile RvExcFrame*>(ptr);
  out.mepc = static_cast<uint32_t>(frame->mepc);
  out.mcause = static_cast<uint32_t>(frame->mcause);
  out.mtval = static_cast<uint32_t>(frame->mtval);
  out.mstatus = static_cast<uint32_t>(frame->mstatus);
  out.ra = static_cast<uint32_t>(frame->ra);
  out.sp = static_cast<uint32_t>(frame->sp);
  out.a0 = static_cast<uint32_t>(frame->a0);
  out.a4 = static_cast<uint32_t>(frame->a4);
  out.a5 = static_cast<uint32_t>(frame->a5);
  out.valid = 1;
}
#else
inline void captureCrashRegisters(CrashRegisters& out, int) { out.valid = 0; }
#endif
