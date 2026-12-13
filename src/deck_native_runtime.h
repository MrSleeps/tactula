#pragma once
#include <Arduino.h>
struct NativeRuntimeContext {
  struct Destructor { void (*fn)(void*); void* arg; };
  Destructor dtors[64]{};
  size_t count=0;
  bool overflow=false;
  char missing[128]{};
  void* dsoToken=nullptr;
};
void nativeRuntimeSelect(NativeRuntimeContext* context);
// One dedicated P4 inference task; do not change the global ELF resolver.
void nativeRuntimeSelectWorker(NativeRuntimeContext* context,unsigned slot=0);
void nativeRuntimeFinalize(NativeRuntimeContext& context);
