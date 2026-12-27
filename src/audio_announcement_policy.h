#pragma once
#include <stdint.h>

// Announcement playback is separate from the underlying media state on some
// HA players. Allow a little time for network/startup overhead; never infer
// clip completion from unrelated music state.
constexpr uint32_t AUDIO_ANNOUNCEMENT_GUARD_MS = 2500;
constexpr bool audioAnnouncementChimeDone(uint32_t durationMs, uint32_t elapsedMs) {
  return durationMs != 0 && uint64_t(elapsedMs) >= uint64_t(durationMs) + AUDIO_ANNOUNCEMENT_GUARD_MS;
}
constexpr bool audioRemoteRepeatAllowed(bool repeat, bool announce, uint32_t durationMs) {
  return repeat && (!announce || durationMs != 0);
}
constexpr uint32_t audioRemoteReplayDuration(bool announce, uint32_t durationMs) {
  return !announce || !durationMs ? durationMs :
      durationMs > UINT32_MAX - AUDIO_ANNOUNCEMENT_GUARD_MS ? UINT32_MAX :
      durationMs + AUDIO_ANNOUNCEMENT_GUARD_MS;
}
