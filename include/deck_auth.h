#pragma once

#include <Arduino.h>

// Optional HTTP Basic Auth for the local device portal.
// Username is permanently "admin"; no sessions or extra dependencies.
namespace deckAuth {
  void begin();
  bool enabled();
  bool verifyBasicHeader(const String& authorization);
  bool setPassword(const String& password);
  bool disable();
  // Separate local touchscreen PIN; never returned by a portal API.
  enum class PinResult { Accepted, Incorrect, Locked };
  bool devicePinEnabled();
  bool validDevicePin(const char* pin);
  bool setDevicePin(const char* pin);
  bool clearDevicePin();
  PinResult verifyDevicePin(const char* pin);
  bool widgetPinEnabled();
  bool setWidgetPin(const char* pin);
  bool clearWidgetPin();
  PinResult verifyWidgetPin(const char* pin);
  uint32_t widgetPinRevision();
  // 0 = legacy editor behaviour, 1 = allow, 2 = require PIN, 3 = disabled.
  enum DashboardPolicy : uint8_t { Legacy = 0, Allow = 1, RequirePin = 2, Disabled = 3 };
  uint8_t editorPolicy();
  uint8_t quickPolicy();
  uint16_t lockSeconds();
  uint16_t quickGraceSeconds();
  uint32_t dashboardPolicyRevision();
  bool saveDashboardPolicy(uint8_t editor, uint8_t quick, uint16_t seconds, uint16_t grace = 120);
}
