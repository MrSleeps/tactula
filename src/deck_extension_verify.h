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
int extensionSha256(const uint8_t* data,size_t length,uint8_t digest[32]);
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
bool extensionSoftwareSha();
void extensionSetSoftwareSha(bool software);
#endif
}
