#pragma once
#include "deck_ha.h"
namespace deck {
struct NativeHaContext;
NativeHaContext* nativeHaCreate();
void nativeHaDestroy(NativeHaContext*);
void nativeHaSelect(NativeHaContext*);
void nativeHaPump(NativeHaContext*);
bool nativeHaLookup(const String&,uint32_t,HaRegDone);
void nativeHaSubscribe(const char* const*,size_t,HaRawHook);
}
