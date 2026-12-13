#pragma once
#include <Arduino.h>
constexpr size_t WAKE_MODEL_MAX=256*1024;
bool wakeStoreModel(const uint8_t* data,size_t size,String& error);
