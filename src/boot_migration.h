#pragma once
#include <stddef.h>
#include <stdint.h>

// Synchronous, loop-task-only startup migrations. Each task owns its durable
// completion evidence on the storage it modifies (not a global NVS flag).
// Tasks must be safe to resume after interruption, and never restart the MCU.
namespace bootmigration {
enum class State : uint8_t { Begin, Progress, Verify, Complete, Failed };
struct Event {
  State state;
  const char* id;
  const char* title;
  const char* detail;
  unsigned done, total;
};
using Observer = void (*)(const Event&);
struct Progress {
  Observer observer;
  const char* id;
  const char* title;
  void report(State state, const char* detail, unsigned done = 0, unsigned total = 0) const {
    if (observer) observer({state, id, title, detail, done, total});
  }
  void update(const char* detail, unsigned done = 0, unsigned total = 0) const {
    report(State::Progress, detail, done, total);
  }
};
struct Task {
  const char* id;  // stable versioned identifier
  const char* title;
  bool (*needed)();
  bool (*apply)(const Progress&);
  bool (*verify)();
  bool (*commit)(); // optional durable completion marker, after verification
};
enum class Outcome : uint8_t { None, Complete, Failed, Deferred };

// The application calls this once before loading the dashboard, even
// without a display. Storage-specific registries run after their mounts.
void runBeforeDashboard(Observer observer = nullptr);

// Firmware wrapper: defer unfinished migrations following a panic/watchdog
// reset instead of repeating the same failing operation in a boot loop.
Outcome runGuarded(const Task* tasks, size_t count, Observer observer = nullptr);
inline bool deferInterruptedRun(bool previousActive, bool abnormalReset) {
  return previousActive && abnormalReset;
}

// Ordered, single attempt per boot; stop dependent tasks on failure.
// A subsequent normal boot may resume remaining work based on actual state.
inline Outcome run(const Task* tasks, size_t count, Observer observer = nullptr) {
  Outcome outcome = Outcome::None;
  for (size_t i = 0; i < count; ++i) {
    const Task& task = tasks[i];
    if (!task.needed()) continue;
    const Progress p{observer, task.id, task.title};
    p.report(State::Begin, "Preparing migration...");
    if (!task.apply(p)) {
      p.report(State::Failed, "Migration incomplete");
      return Outcome::Failed;
    }
    p.report(State::Verify, "Checking migration...");
    if (!task.verify() || (task.commit && !task.commit())) {
      p.report(State::Failed, "Migration verification incomplete");
      return Outcome::Failed;
    }
    p.report(State::Complete, "Migration complete", 1, 1);
    outcome = Outcome::Complete;
  }
  return outcome;
}
}  // namespace bootmigration
