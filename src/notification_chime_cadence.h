#pragma once
#include <stdint.h>

// Pace each output independently. An interval of zero is intentionally a
// one-shot; an unknown remote duration must not cause uncontrolled retries.
class NotificationChimeCadence {
  uint32_t intervalMs=0, lastMs=0;
  bool active=false, first=true;
public:
  void begin(bool enabled, uint32_t interval) { active=enabled; intervalMs=interval; first=true; }
  void stop() { active=false; }
  bool enabled() const { return active; }
  bool due(uint32_t now) const { return active && (first || now-lastMs>=intervalMs); }
  void played(uint32_t now) {
    lastMs=now; first=false;
    if(!intervalMs) stop();
  }
};
constexpr uint32_t notificationChimeInterval(uint32_t durationMs, uint32_t gapMs) {
  return !durationMs ? 0 :
    uint64_t(durationMs)+gapMs>0x7fffffffu ? 0x7fffffffu :
    durationMs+gapMs<3000u ? 3000u : durationMs+gapMs;
}
