# Persistent crash diagnostics

Tactula retains the latest panic in RTC memory through a restart and archives
it to LittleFS during normal startup. The crash is available in the serial
boot log and under **Debug → Last recorded crash** in the web portal, using
the existing status response. A serial monitor does not have to be attached
when the panic occurs. The record persists across reboots and firmware updates. Its presence alone does not establish a new crash; compare the recorded ELF fingerprint, reset reason and uptime with the matching build.

ESP32-P4 builds also record the saved RISC-V exception frame, when available:

- MEPC: saved exception program counter
- MCAUSE: saved trap cause (ESP-IDF can also use pseudo causes)
- MTVAL: saved trap value, which may identify a faulting address or instruction
- MSTATUS: saved machine status
- RA, SP: return address and stack pointer
- A0, A4, A5: selected argument/working registers

The panic callback copies a fixed number of words from the saved ESP-IDF
frame, not the live CPU registers inside the callback. It does not allocate,
format text or write to flash. A missing or invalid frame is explicitly
reported as unavailable. ESP32-S3 retains its existing PC/backtrace capture.
Older archived records remain readable but cannot acquire missing register
values retrospectively.

When reporting a crash, copy the entire record including the ELF SHA-256.
Decode addresses against the matching build's ELF, not the recovery firmware.
For example on P4:

```sh
riscv32-esp-elf-addr2line -e firmware.elf -a -f -C -i 0xADDRESS
```

A sampled backtrace can contain non-return addresses. Do not infer the root
cause from a symbol name alone. The machine cause, trap value and disassembly
at MEPC help distinguish an invalid memory access from another failure.

This is additional diagnostics, not a crash fix. Hard power loss, some resets,
or a panic that cannot reach the existing Arduino callback may not leave a
new record. No settings, Wi-Fi or SD data formats are changed by this feature.
For hardware verification, build both P4 targets and S3, confirm the Debug
page works after a normal boot, and collect a new record if a panic happens.
