#include "debug_log.h"
#include "crash_log.h"
#include "crash_registers.h"
#include "config.h"
#include <Preferences.h>
#include <LittleFS.h>
#include "deck_config.h"
#include <esp_app_desc.h>
#include <esp_attr.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <cstring>

namespace {

constexpr uint32_t LEGACY_CRASH_MAGIC = 0x43524153;
constexpr uint32_t ELF_CRASH_MAGIC = 0x43524154;  // includes full ELF identity
constexpr uint32_t CRASH_MAGIC = 0x43524155;      // also includes saved exception registers
constexpr unsigned CRASH_DEPTH = 16;

struct CrashRecord {
  uint32_t magic;
  int core;
  uint32_t pc;
  char reason[48];
  bool corrupt, more;
  uint8_t depth;
  uint32_t backtrace[CRASH_DEPTH];
  char elf[65]; // appended: the legacy record prefix remains readable
  CrashRegisters registers; // append-only, valid for CRASH_MAGIC records
};
RTC_NOINIT_ATTR CrashRecord s_rec;
// Prepared during normal boot, before registering the panic handler.
// Never query the flash/app descriptor or allocate inside the panic hook.
DRAM_ATTR char s_runningElf[65];
String s_last;
bool s_newCrash = false;
constexpr const char* CRASH_PATH = "/tactula-crash.log";
constexpr const char* CRASH_TEMP = "/tactula-crash.tmp";
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
constexpr uint32_t TRACE_MAGIC=0x54524331;
constexpr unsigned TRACE_COUNT=6;
struct TraceEntry { uint32_t sequence,ms,detail; char stage[28],id[32]; };
struct TraceRing { uint32_t next; TraceEntry entries[TRACE_COUNT]; };
struct TraceMemory { uint32_t magic; char sha[9]; TraceRing cores[2]; };
RTC_NOINIT_ATTR TraceMemory trace;
portMUX_TYPE traceMux=portMUX_INITIALIZER_UNLOCKED;
String s_traceLast;
constexpr const char* TRACE_PATH="/tactula-crash-trace.log";
constexpr const char* TRACE_TEMP="/tactula-crash-trace.tmp";

void collectTrace(){
  if(trace.magic!=TRACE_MAGIC)return;
  s_traceLast="";
  char line[128];
  snprintf(line,sizeof(line),"Previous boot ELF %.8s\n",trace.sha);
  s_traceLast+=line;
  for(unsigned core=0;core<2;++core){
    const auto& ring=trace.cores[core];
    const uint32_t end=ring.next;
    const uint32_t start=end>TRACE_COUNT?end-TRACE_COUNT:0;
    for(uint32_t i=start;i<end;++i){
      const auto& e=ring.entries[i%TRACE_COUNT];
      if(e.sequence!=i+1)continue;
      snprintf(line,sizeof(line),"%lu ms core %u %.27s %.31s [%lu]\n",
        (unsigned long)e.ms,core,e.stage,e.id,(unsigned long)e.detail);
      s_traceLast+=line;
    }
  }
  debugSerial.println(s_traceLast);
}
void beginTrace(){
  memset(&trace,0,sizeof(trace));
  esp_app_get_elf_sha256(trace.sha,sizeof(trace.sha));
  trace.magic=TRACE_MAGIC;
}
bool readTraceFile(const char* path,String& out){
  File f=LittleFS.open(path,"r");
  if(!f||!f.size()||f.size()>2048)return false;
  const size_t size=f.size();
  out=f.readString();f.close();
  return out.length()==size&&out.startsWith("Previous boot ELF ");
}
void storeTrace(bool fresh){
  if(!fresh){String old;if(readTraceFile(TRACE_PATH,old))s_traceLast=old;return;}
  if(!s_traceLast.length())return;
  File f=LittleFS.open(TRACE_TEMP,"w");if(!f)return;
  const size_t n=f.print(s_traceLast);f.close();
  String check;
  if(n!=s_traceLast.length()||!readTraceFile(TRACE_TEMP,check)||check!=s_traceLast||
     !LittleFS.rename(TRACE_TEMP,TRACE_PATH)||!readTraceFile(TRACE_PATH,check)||check!=s_traceLast)
    debugSerial.println("Crash trace: archive failed; previous boot trace remains available in RAM");
}
#endif

// Panic context: plain copies only. Needs -Wl,--wrap=esp_panic_handler.
void onPanic(arduino_panic_info_t* info, void*) {
  s_rec.magic = 0;
  for (unsigned i = 0; i < sizeof(s_rec.elf); ++i) s_rec.elf[i] = s_runningElf[i];
  s_rec.core = info->core;
  s_rec.pc = (uint32_t)info->pc;
  const char* reason = info->reason ? info->reason : "";
  size_t n = 0;
  for (; n < sizeof(s_rec.reason) - 1 && reason[n]; n++) s_rec.reason[n] = reason[n];
  s_rec.reason[n] = 0;
  s_rec.depth = info->backtrace_len < CRASH_DEPTH ? info->backtrace_len : CRASH_DEPTH;
  for (unsigned i = 0; i < s_rec.depth; i++) s_rec.backtrace[i] = info->backtrace[i];
  s_rec.corrupt = info->backtrace_corrupt;
  s_rec.more = info->backtrace_continues || info->backtrace_len > CRASH_DEPTH;
  captureCrashRegisters(s_rec.registers, info->core);
  s_rec.magic = CRASH_MAGIC;
}

}  // namespace

#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
void extensionCrashTrace(const char* stage,const char* id,uint32_t detail){
  if(trace.magic!=TRACE_MAGIC)return;
  const uint32_t now=millis();
  portENTER_CRITICAL(&traceMux);
  const unsigned core=unsigned(xPortGetCoreID());
  if(core>1){portEXIT_CRITICAL(&traceMux);return;}
  auto& ring=trace.cores[core];
  const uint32_t seq=ring.next;
  auto& entry=ring.entries[seq%TRACE_COUNT];
  entry.sequence=0;
  entry.ms=now;entry.detail=detail;
  size_t i=0;for(;i<sizeof(entry.stage)-1&&stage[i];++i)entry.stage[i]=stage[i];entry.stage[i]=0;
  i=0;for(;i<sizeof(entry.id)-1&&id[i];++i)entry.id[i]=id[i];entry.id[i]=0;
  entry.sequence=seq+1;
  ring.next=seq+1;
  portEXIT_CRITICAL(&traceMux);
}
const String& lastExtensionCrashTrace(){return s_traceLast;}
#endif

void crashLogBegin() {
  Preferences prefs;
  // RTC memory holds garbage after power-on.
  if ((s_rec.magic == CRASH_MAGIC || s_rec.magic == ELF_CRASH_MAGIC ||
       s_rec.magic == LEGACY_CRASH_MAGIC) &&
      esp_reset_reason() != ESP_RST_POWERON) {
    // Old records did not store their own identity. Never substitute the
    // recovering firmware's hash: OTA rollback can change the running image.
    bool validElf = (s_rec.magic == CRASH_MAGIC || s_rec.magic == ELF_CRASH_MAGIC) && s_rec.elf[64] == 0;
    for (unsigned i = 0; validElf && i < 64; ++i) {
      const char ch = s_rec.elf[i];
      validElf = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    }
    const char* sha = validElf ? s_rec.elf : "unknown";
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
    if(trace.magic==TRACE_MAGIC)collectTrace();
#endif
    char line[400];
    int len = snprintf(line, sizeof(line), "elf %s core %d %.47s pc 0x%08lx bt", sha, s_rec.core,
                       s_rec.reason, (unsigned long)s_rec.pc);
    for (unsigned i = 0; i < s_rec.depth && i < CRASH_DEPTH && len < (int)sizeof(line) - 12; i++)
      len += snprintf(line + len, sizeof(line) - len, " 0x%08lx", (unsigned long)s_rec.backtrace[i]);
    if (len < (int)sizeof(line) - 12)
      snprintf(line + len, sizeof(line) - len, "%s", s_rec.corrupt ? " |corrupt" : s_rec.more ? " ..." : "");
    s_last = line;
    // Format only after reboot: the panic handler stores numeric words only.
    if (s_rec.magic == CRASH_MAGIC && s_rec.registers.valid == 1) {
      const auto& r = s_rec.registers;
      char registers[192];
      snprintf(registers, sizeof(registers),
        "\nRISC-V frame: MEPC=0x%08lx MCAUSE=0x%08lx MTVAL=0x%08lx MSTATUS=0x%08lx"
        " RA=0x%08lx SP=0x%08lx A0=0x%08lx A4=0x%08lx A5=0x%08lx",
        (unsigned long)r.mepc, (unsigned long)r.mcause, (unsigned long)r.mtval,
        (unsigned long)r.mstatus, (unsigned long)r.ra, (unsigned long)r.sp,
        (unsigned long)r.a0, (unsigned long)r.a4, (unsigned long)r.a5);
      s_last += registers;
    }
#if defined(CONFIG_IDF_TARGET_ARCH_RISCV) && CONFIG_IDF_TARGET_ARCH_RISCV
    else if (s_rec.magic == CRASH_MAGIC) {
      s_last += "\nRISC-V frame: unavailable";
    }
#endif
    debugSerial.printf("Last crash: %s\n", s_last.c_str());
    s_newCrash = true;
  } else if (prefs.begin(NVS_NAMESPACE, true)) {
    if (prefs.isKey("crash")) s_last = prefs.getString("crash", "");
    prefs.end();
  }
  // Keep a newly captured RTC record until verified persistent storage succeeds.
  if (!s_newCrash) s_rec.magic = 0;
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
  beginTrace();
#endif
  const auto* app = esp_app_get_description();
  if (app) {
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 32; ++i) {
      s_runningElf[i * 2] = hex[app->app_elf_sha256[i] >> 4];
      s_runningElf[i * 2 + 1] = hex[app->app_elf_sha256[i] & 15];
    }
    s_runningElf[64] = 0;
  }
  set_arduino_panic_handler(onPanic, nullptr);
}

static bool readCrashFile(const char* path, String& value) {
  File file = LittleFS.open(path, "r");
  if (!file || !file.size() || file.size() > 768) return false;
  const size_t length = file.size();
  value = file.readString();
  file.close();
  return value.length() == length && value.startsWith("elf ");
}

void crashLogStorageBegin() {
  if (!deck::deckFsReady()) {
    debugSerial.println("Crash log: LittleFS unavailable; NVS record retained");
    return;
  }
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
  storeTrace(s_newCrash);
#endif
  String existing;
  const bool hasFile = readCrashFile(CRASH_PATH, existing);
  if (!s_newCrash && hasFile) s_last = existing;
  if (!s_last.length()) return;
  if (!hasFile || existing != s_last) {
    File file = LittleFS.open(CRASH_TEMP, "w");
    if (!file) return;
    const size_t written = file.print(s_last);
    file.close();
    String check;
    if (written != s_last.length() || !readCrashFile(CRASH_TEMP, check) ||
        check != s_last || !LittleFS.rename(CRASH_TEMP, CRASH_PATH) ||
        !readCrashFile(CRASH_PATH, check) || check != s_last) {
      debugSerial.println("Crash log: archive verification failed; NVS/RTC record retained");
      return;
    }
  }
  s_rec.magic = 0;
  s_newCrash = false;
  Preferences prefs;
  if (prefs.begin(NVS_NAMESPACE, false)) {
    if (prefs.isKey("crash")) {
      const bool removed = prefs.remove("crash");
      debugSerial.println(removed ? "Crash log: archived to LittleFS; reclaimed NVS entries" :
                                    "Crash log: archived; old NVS record could not be removed");
    }
    prefs.end();
  }
}

const String& lastCrash() { return s_last; }
