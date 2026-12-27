// Deck UI: screen sleep and wake from presence (presenceSettings, Screen page).
#include "deck_ui_int.h"
#include "voice_orb_policy.h"

namespace deckui {

bool s_present = false;     // a Home Assistant presence entity says someone is there
uint32_t s_activeMs = 0;    // last touch, presence or wake request
uint32_t s_presenceEval = 0;
uint32_t s_presentMs = 0;   // last tick with presence, 0 = none since boot

bool presenceNow() {
  const PresenceSettings& p = presenceSettings;
  for (const String& id : p.entities) {
    HaEntity e;
    if (id.length() && haGetEntity(id, e) && e.known && (e.state == "on" || e.state == "home")) return true;
  }
  return false;
}

// New config: the timer starts again.
void presenceRestart() { s_activeMs = millis(); }

void presenceWake() {
  s_activeMs = millis();
  wakeDisplay();
}

void presenceTick(bool ignoreTouch) {
  static orb_policy::TouchWatermark activity;
  const uint32_t touch=touchLastActivity();
  // Record even on a throttled tick, including the contact release timestamp.
  const bool touchCounts=activity.accepts(touch,ignoreTouch);
  const uint32_t now = millis();
  if (!s_activeMs) s_activeMs = now | 1;
  if (now - s_presenceEval < 250) return;
  s_presenceEval = now;
  const PresenceSettings& p = presenceSettings;
  const bool present = presenceNow();
  // Arrival also undoes a manual off; staying present only holds the timer.
  if (present && !s_present && !p.frame) presenceWake();
  s_present = present;
  if (present) {
    if (!p.frame) s_activeMs = now;
    s_presentMs = now | 1;
  }
  // Night wake holds for the sleep timer after presence ends.
  setNightWakePresence(present || (s_presentMs && p.sleepMin && now - s_presentMs < p.sleepMin * 60000UL));
  if (touchCounts && (int32_t)(touch - s_activeMs) > 0) s_activeMs = touch;
  // An open media details card can act as a now-playing display. Only
  // suspend the idle timer, not manual off or scheduled night brightness.
  if (p.mediaKeepAwake && mediaCardOpen() && !manualDisplayOff() && !nightScreenOff())
    s_activeMs = now;
  if ((countdownAlarmOpen() || notificationHoldsFrame()) && !manualDisplayOff() && !nightScreenOff()) s_activeMs = now;
  const bool sleep = p.sleepMin && getScreenState() == SCREEN_DECK && now - s_activeMs >= p.sleepMin * 60000UL;
  if (!frameSleep(sleep)) setIdleSleep(sleep, (uint8_t)((p.dimPct * 255 + 50) / 100));
}

}  // namespace deckui

using namespace deckui;

void deckPresenceWake() { presenceWake(); }

void deckPresenceApply() {
  haSetEntities(entityIds());
  presenceRestart();
}

void deckPresenceJson(JsonObject out) {
  const PresenceSettings& p = presenceSettings;
  out["present"] = s_present;
  out["asleep"] = idleSleepActive();
  out["idle_s"] = (millis() - s_activeMs) / 1000;
  out["sleep_min"] = p.sleepMin;
  JsonObject states = out["states"].to<JsonObject>();
  for (const String& id : p.entities) {
    if (!id.length()) continue;
    HaEntity e;
    states[id] = haGetEntity(id, e) && e.known ? e.state : String("?");
  }
}
