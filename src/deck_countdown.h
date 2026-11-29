#pragma once
#include <stdint.h>
class Countdown {
public:
  enum State : uint8_t { Idle, Running, Paused, Finished };
  static constexpr uint32_t MaxSeconds = 180 * 60;
  State state = Idle;
  uint32_t duration = 300;
  uint64_t endUs = 0, pausedUs = 0;
  uint32_t seconds(uint64_t now) const {
    const uint64_t us = state == Running ? (endUs > now ? endUs - now : 0) :
                        state == Paused ? pausedUs : state == Finished ? 0 : uint64_t(duration)*1000000;
    return uint32_t((us + 999999)/1000000);
  }
  void select(int64_t value) {
    if (state != Idle) return;
    duration = value < 1 ? 1 : value > MaxSeconds ? MaxSeconds : uint32_t(value);
  }
  void start(uint64_t now) {
    if (state != Idle) return;
    endUs = now + uint64_t(duration)*1000000;
    state = Running;
  }
  bool tick(uint64_t now) {
    if (state != Running || now < endUs) return false;
    state = Finished;
    return true;
  }
  void toggle(uint64_t now) {
    if (state == Running && now < endUs) { pausedUs = endUs - now; state = Paused; }
    else if (state == Paused) { endUs = now + pausedUs; state = Running; }
  }
  void add(uint64_t now, uint32_t extra) {
    if (state != Running && state != Paused) return;
    uint64_t us = state == Paused ? pausedUs : endUs > now ? endUs-now : 0;
    if (!us) return;
    us += uint64_t(extra)*1000000;
    if (us > uint64_t(MaxSeconds)*1000000) us = uint64_t(MaxSeconds)*1000000;
    if (state == Paused) pausedUs = us;
    else endUs = now+us;
  }
  void cancel() { state = Idle; endUs = pausedUs = 0; }
};

 // Remote repeat is scheduled only after an accepted playback request.
 // One outstanding request at a time; no replay on error or dismissal.
class TimerReplay {
  uint32_t durationMs = 0;
  uint64_t nextUs = 0;
  bool enabled = false, startedIdle = false, sawPlayback = false, stillBusy = false, ended = false;
  uint64_t acceptedUs = 0;
public:
  void begin(uint32_t ms, bool repeat = true) { stop(); durationMs = ms; enabled = repeat; }
  void stop() { enabled = false; durationMs = 0; nextUs = acceptedUs = 0; startedIdle = sawPlayback = stillBusy = ended = false; }
  void requested(bool idle) { startedIdle = idle; sawPlayback = stillBusy = ended = false; acceptedUs = 0; }
  // A transition from idle to active can be associated with the alarm.
  // If music was already playing, use the measured duration instead.
  void observe(bool active, bool idle) {
    if (!enabled) return;
    if (active) { sawPlayback = true; stillBusy = true; ended = false; }
    else if (idle) {
      if (sawPlayback || !startedIdle) ended = true;
      stillBusy = false;
    }
  }
  bool watching() const { return enabled; }
  bool noFeedback(uint64_t now) const {
    return enabled && !durationMs && acceptedUs && !sawPlayback && !ended && now-acceptedUs >= 20000000ULL;
  }
  void accepted(uint64_t now) {
    if (!enabled) return;
    acceptedUs = now ? now : 1;
    if (!durationMs) return;
    const uint64_t intervalMs = uint64_t(durationMs) + 300;
    nextUs = now + (intervalMs < 1000 ? 1000 : intervalMs) * 1000;
  }
  bool due(uint64_t now) {
    if (!enabled || !acceptedUs) return false;
    if (!durationMs) {
      if (!ended || now-acceptedUs < 1000000ULL) return false;
    } else {
      if (!nextUs || now < nextUs) return false;
      // Only trust an active state associated with an initially idle player.
      if (startedIdle && sawPlayback && stillBusy && now-nextUs < 10000000ULL) return false;
    }
    nextUs = acceptedUs = 0;
    return true;
  }
};
