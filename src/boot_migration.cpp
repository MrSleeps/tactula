#include "boot_migration.h"
#include "deck_sd.h"
#include "debug_log.h"
#include <esp_attr.h>
#include <esp_system.h>

namespace bootmigration {
namespace {
constexpr uint32_t ACTIVE_MAGIC = 0x4D494752; // MIGR
RTC_NOINIT_ATTR uint32_t s_active;
void logEvent(const Event& e) {
  // Keep headless devices diagnosable without printing every file.
  if (e.state != State::Progress || !e.done || e.done == e.total)
    debugSerial.printf("Migration %s: %s\n", e.id, e.detail);
}
}

Outcome runGuarded(const Task* tasks, size_t count, Observer observer) {
  bool pending = false;
  for (size_t i = 0; i < count; ++i) pending |= tasks[i].needed();
  if (!pending) { s_active = 0; return Outcome::None; }
  const auto reason = esp_reset_reason();
  const bool abnormal = reason == ESP_RST_PANIC || reason == ESP_RST_INT_WDT ||
                        reason == ESP_RST_TASK_WDT || reason == ESP_RST_WDT;
  if (deferInterruptedRun(s_active == ACTIVE_MAGIC, abnormal)) {
    // Leave the guard set across further abnormal resets. A deliberate
    // restart or power cycle allows an idempotent retry.
    debugSerial.println("Migration: deferred after interrupted panic/watchdog reset");
    if (observer) observer({State::Failed, "interrupted", "Migration deferred",
                            "Previous migration was interrupted", 0, 0});
    return Outcome::Deferred;
  }
  s_active = ACTIVE_MAGIC;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  const Outcome result = run(tasks, count, observer ? observer : logEvent);
  s_active = 0;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  return result;
}

void runBeforeDashboard(Observer observer) {
  // Future LittleFS/config/extension migrations can register their task
  // arrays in this phase. Prerequisite settings and mount operations are
  // intentionally outside it; no networking or dashboard assets yet.
  deck::wallStorageFinish(observer);
}
}  // namespace bootmigration
