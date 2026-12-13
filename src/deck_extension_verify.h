#pragma once
#include <Arduino.h>
#include <ArduinoJson.h>
namespace deck {
// Verifies exact signed payload bytes; no trust key means fail closed.
// Caller must also enforce sequence, revocation and compatibility.
bool verifyExtensionEnvelope(const String& envelope,const char* publicPem,JsonDocument& payload,String& error);
// Official catalogue and release verification always uses the embedded publisher key.
bool verifyOfficialExtensionEnvelope(const String& envelope,JsonDocument& payload,String& error);
bool verifyExtensionFile(const char* path,size_t expectedSize,const char* expectedSha256,String& error);
}
