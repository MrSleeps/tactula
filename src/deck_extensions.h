#pragma once
#include <Arduino.h>
namespace deck {
bool extensionRequest(const String& action,const String& id,String& error);
String extensionStatus();
void extensionPoll();
bool extensionBusy();
bool extensionMayStart(const String& id,String& error);
bool extensionTransitioning();
bool extensionManaged(const String& id);
}
