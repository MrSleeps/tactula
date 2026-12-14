#pragma once
#include <stdint.h>

namespace waveshareDma {
// Separate namespace/key from the Guition guard and old one-shot trial.
// ACTIVE states retain the ability to detect a crash after boot validation.
enum Mode : uint8_t {
  Auto=0, Pending=1, Recovery=2, RetryReady=3, RetryPending=4,
  Locked=5, Disabled=6, Active=7, RetryActive=8, Unavailable=255
};
constexpr Mode forImage(Mode mode,bool changed) {
  return changed && mode!=Disabled ? Auto : mode;
}
constexpr Mode afterReset(Mode mode,bool normal) {
  // An unconfirmed attempt interrupted by even a power cycle is treated
  // as failed: a user may have power-cycled a blank display.
  switch(mode) {
    case Pending: return Recovery;
    case RetryPending: return Locked;
    case Active: return normal ? Auto : Recovery;
    case RetryActive: return normal ? RetryReady : Locked;
    default: return mode;
  }
}
constexpr Mode arm(Mode mode) {
  return mode==Auto ? Pending : mode==RetryReady ? RetryPending : Unavailable;
}
constexpr Mode validate(Mode mode) {
  return mode==Pending ? Active : mode==RetryPending ? RetryActive : Unavailable;
}
static_assert(forImage(Locked,true)==Auto);
static_assert(forImage(Disabled,true)==Disabled);
static_assert(afterReset(Pending,true)==Recovery);
static_assert(afterReset(RetryPending,false)==Locked);
static_assert(afterReset(Active,true)==Auto);
static_assert(afterReset(Active,false)==Recovery);
static_assert(afterReset(RetryActive,true)==RetryReady);
static_assert(afterReset(RetryActive,false)==Locked);
static_assert(arm(Recovery)==Unavailable);
static_assert(arm(RetryReady)==RetryPending);
static_assert(validate(Pending)==Active);
static_assert(validate(RetryPending)==RetryActive);
} // namespace waveshareDma
