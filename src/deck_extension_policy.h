#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
namespace deck {
// All inputs to these policies come from verified envelopes, never browser metadata.
bool extensionCataloguePolicy(JsonVariantConst catalogue, uint64_t now, uint64_t floor, String& error);
bool extensionBoardCompatible(JsonVariantConst release);
bool extensionReleasePolicy(JsonVariantConst release, const char* firmware, String& error);
bool extensionReleaseMatches(JsonVariantConst advertised, JsonVariantConst manifest, String& error);
bool extensionRevoked(JsonVariantConst catalogue, const char* sha256);
}
