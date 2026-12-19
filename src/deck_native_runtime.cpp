#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
#include "deck_native_runtime.h"
#include "esp_elf.h"
#include "debug_log.h"
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <esp_heap_caps.h>
#include <cmath>
#include <cctype>
#include <ctime>
#include <esp_random.h>
#if defined(__riscv)
#include <esp_timer.h>
#endif
#include "deck_native_ha.h"
#include <lvgl.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Linker aliases for actual Arduino String ABI (Xtensa 32-bit).
// These declarations are used only to take symbol addresses, never to call them.
extern "C" void runtime_sym_0() asm("_ZN6StringC1EPKc");
extern "C" void runtime_sym_1() asm("_ZN6StringC2EPKc");
extern "C" void runtime_sym_2() asm("_ZN6StringC1ERKS_");
extern "C" void runtime_sym_3() asm("_ZN6StringC2ERKS_");
extern "C" void runtime_sym_4() asm("_ZN6StringD1Ev");
extern "C" void runtime_sym_5() asm("_ZN6StringD2Ev");
extern "C" void runtime_sym_6() asm("_ZN6String6concatEPKc");
extern "C" void runtime_sym_7() asm("_ZN6StringaSEPKc");
extern "C" void runtime_sym_8() asm("_ZNK6String6equalsEPKc");
extern "C" void runtime_sym_9() asm("_Znwj");
extern "C" void runtime_sym_10() asm("_ZdlPv");
extern "C" void runtime_sym_11() asm("_ZdlPvj");
extern "C" void extra_sym_0() asm("_ZN6String11toUpperCaseEv");
extern "C" void extra_sym_1() asm("_ZN6StringaSEOS_");
extern "C" void extra_sym_2() asm("_ZN6StringaSERKS_");
extern "C" void extra_sym_3() asm("_ZNK6String16equalsIgnoreCaseERKS_");
extern "C" void extra_sym_4() asm("_ZNK6String6equalsERKS_");
extern "C" void extra_sym_5() asm("_ZplRK15StringSumHelperPKc");
extern "C" void extra_sym_6() asm("_ZplRK15StringSumHelperRK6String");
extern "C" void extra_sym_7() asm("_ZSt20__throw_length_errorPKc");
extern "C" void extra_sym_8() asm("_ZN6StringC1EOS_");
extern "C" void extra_sym_9() asm("_ZN6StringC2EOS_");
extern "C" void compiler_sym_0() asm("__adddf3");
extern "C" void compiler_sym_1() asm("__eqdf2");
extern "C" void compiler_sym_2() asm("__extendsfdf2");
extern "C" void compiler_sym_3() asm("__fixdfsi");
extern "C" void compiler_sym_4() asm("__fixunsdfsi");
extern "C" void compiler_sym_5() asm("__floatdisf");
extern "C" void compiler_sym_6() asm("__floatundidf");
extern "C" void compiler_sym_7() asm("__floatundisf");
extern "C" void compiler_sym_8() asm("__floatunsidf");
extern "C" void compiler_sym_9() asm("__gedf2");
extern "C" void compiler_sym_10() asm("__gtdf2");
extern "C" void compiler_sym_11() asm("__ledf2");
extern "C" void compiler_sym_12() asm("__ltdf2");
extern "C" void compiler_sym_13() asm("__muldf3");
extern "C" void compiler_sym_14() asm("__nedf2");
extern "C" void compiler_sym_15() asm("__subdf3");
extern "C" void compiler_sym_16() asm("__truncdfsf2");
extern "C" void compiler_sym_17() asm("__udivdi3");
extern "C" void compiler_sym_18() asm("__umoddi3");
extern "C" void common_sym_0() asm("_ZN6String11toLowerCaseEv");
extern "C" void common_sym_1() asm("_ZN6String4trimEv");
extern "C" void common_sym_2() asm("_ZN6String6concatERKS_");
extern "C" void common_sym_3() asm("_ZN6StringC1EO15StringSumHelper");
extern "C" void common_sym_4() asm("_ZN6StringC1Efj");
extern "C" void common_sym_5() asm("_ZN6StringC1Ehh");
extern "C" void common_sym_6() asm("_ZN6StringC1Eih");
extern "C" void common_sym_7() asm("_ZN6StringC1Ejh");
extern "C" void common_sym_8() asm("_ZN6StringixEj");
extern "C" void common_sym_9() asm("_ZNK6String10startsWithERKS_");
extern "C" void common_sym_10() asm("_ZNK6String7indexOfEc");
extern "C" void common_sym_11() asm("_ZNK6String7indexOfEcj");
extern "C" void common_sym_12() asm("_ZNK6String9substringEjj");
extern "C" void common_sym_13() asm("_ZNK6StringixEj");
extern "C" void common_sym_14() asm("__divsf3");
extern "C" void common_sym_15() asm("__fixdfdi");
extern "C" void common_sym_16() asm("__floatdidf");
extern "C" void common_sym_17() asm("__floatsidf");
extern "C" void common_sym_18() asm("__errno");
#if !defined(__riscv)
extern "C" void common_sym_19() asm("__atomic_exchange_1");
#endif
#if defined(__riscv)
// Exact linker names for compiler support and newlib internals. Only their
// addresses are taken; modules invoke them using the matching SDK ABI.
extern "C" void p4_runtime_sym_0() asm("__ashldi3");
extern "C" void p4_runtime_sym_1() asm("__clzdi2");
extern "C" void p4_runtime_sym_2() asm("__clzsi2");
extern "C" void p4_runtime_sym_3() asm("__divdf3");
extern "C" void p4_runtime_sym_4() asm("__divdi3");
extern "C" void p4_runtime_sym_5() asm("__lshrdi3");
extern "C" void p4_runtime_sym_6() asm("__assert_func");
extern "C" void p4_runtime_sym_7() asm("__getreent");
#endif
namespace {
NativeRuntimeContext* active=nullptr;
std::atomic<TaskHandle_t> activeOwner{nullptr};
std::atomic<TaskHandle_t> workerOwner[2]{};
NativeRuntimeContext* workerContext[2]{};
NativeRuntimeContext* callingContext(){
  auto task=xTaskGetCurrentTaskHandle();
  for(unsigned i=0;i<2;++i)if(workerOwner[i].load(std::memory_order_acquire)==task)return workerContext[i];
  if(activeOwner.load(std::memory_order_acquire)==task)return active;
  return nullptr;
}
int moduleAtexit(void (*fn)(void*),void* arg,void*) {
  auto* context=callingContext();
  if (!context || !fn) return -1;
  if (context->count>=64) { context->overflow=true; return -1; }
  context->dtors[context->count++]={fn,arg}; return 0;
}
// Do not register module destructors with the firmware's global __cxa_atexit.
// Module code is freed after STOP; all owned destructors run first.
int moduleGuardAcquire(uint64_t* g) { return !*reinterpret_cast<uint8_t*>(g); }
void moduleGuardRelease(uint64_t* g) { *reinterpret_cast<uint8_t*>(g)=1; }
void moduleGuardAbort(uint64_t*) {}

void moduleLog(const char* message) {
  if(callingContext() && message) debugSerial.printf("Native module: %.240s\n",message);
}
void* nativeMemchr(const void* data,int ch,size_t size){return const_cast<void*>(memchr(data,ch,size));}
const esp_elfsym exports[]={
  {"malloc",reinterpret_cast<const void*>(&malloc)},
  {"calloc",reinterpret_cast<const void*>(&calloc)},
  {"realloc",reinterpret_cast<const void*>(&realloc)},
  {"free",reinterpret_cast<const void*>(&free)},
  {"memcpy",reinterpret_cast<const void*>(&memcpy)},
  {"memmove",reinterpret_cast<const void*>(&memmove)},
  {"memset",reinterpret_cast<const void*>(&memset)},
  {"memcmp",reinterpret_cast<const void*>(&memcmp)},
  {"strlen",reinterpret_cast<const void*>(&strlen)},
  {"strcmp",reinterpret_cast<const void*>(&strcmp)},
  {"strncmp",reinterpret_cast<const void*>(&strncmp)},
  {"strlcpy",reinterpret_cast<const void*>(&strlcpy)},
  {"strchr",reinterpret_cast<const void*>(&strchr)},
  {"strstr",reinterpret_cast<const void*>(&strstr)},
  {"snprintf",reinterpret_cast<const void*>(&snprintf)},
  {"vsnprintf",reinterpret_cast<const void*>(&vsnprintf)},
  {"memchr",reinterpret_cast<const void*>(&nativeMemchr)},
  {"atoi",reinterpret_cast<const void*>(&atoi)},
  {"strtol",reinterpret_cast<const void*>(&strtol)},
  {"strtoul",reinterpret_cast<const void*>(&strtoul)},
  {"strtof",reinterpret_cast<const void*>(&strtof)},
  {"heap_caps_malloc",reinterpret_cast<const void*>(&heap_caps_malloc)},
  {"heap_caps_calloc",reinterpret_cast<const void*>(&heap_caps_calloc)},
  {"heap_caps_realloc",reinterpret_cast<const void*>(&heap_caps_realloc)},
  {"heap_caps_free",reinterpret_cast<const void*>(&heap_caps_free)},
  {"millis",reinterpret_cast<const void*>(&millis)},
  {"_ZN6StringC1EPKc",reinterpret_cast<const void*>(&runtime_sym_0)},
  {"_ZN6StringC2EPKc",reinterpret_cast<const void*>(&runtime_sym_1)},
  {"_ZN6StringC1ERKS_",reinterpret_cast<const void*>(&runtime_sym_2)},
  {"_ZN6StringC2ERKS_",reinterpret_cast<const void*>(&runtime_sym_3)},
  {"_ZN6StringD1Ev",reinterpret_cast<const void*>(&runtime_sym_4)},
  {"_ZN6StringD2Ev",reinterpret_cast<const void*>(&runtime_sym_5)},
  {"_ZN6String6concatEPKc",reinterpret_cast<const void*>(&runtime_sym_6)},
  {"_ZN6StringaSEPKc",reinterpret_cast<const void*>(&runtime_sym_7)},
  {"_ZNK6String6equalsEPKc",reinterpret_cast<const void*>(&runtime_sym_8)},
  {"_Znwj",reinterpret_cast<const void*>(&runtime_sym_9)},
  {"_ZdlPv",reinterpret_cast<const void*>(&runtime_sym_10)},
  {"_ZdlPvj",reinterpret_cast<const void*>(&runtime_sym_11)},
  {"__cxa_atexit",reinterpret_cast<const void*>(&moduleAtexit)},
  {"__cxa_guard_acquire",reinterpret_cast<const void*>(&moduleGuardAcquire)},
  {"__cxa_guard_release",reinterpret_cast<const void*>(&moduleGuardRelease)},
  {"__cxa_guard_abort",reinterpret_cast<const void*>(&moduleGuardAbort)},

  {"_ZN6String11toUpperCaseEv",reinterpret_cast<const void*>(&extra_sym_0)},
  {"_ZN6StringaSEOS_",reinterpret_cast<const void*>(&extra_sym_1)},
  {"_ZN6StringaSERKS_",reinterpret_cast<const void*>(&extra_sym_2)},
  {"_ZNK6String16equalsIgnoreCaseERKS_",reinterpret_cast<const void*>(&extra_sym_3)},
  {"_ZNK6String6equalsERKS_",reinterpret_cast<const void*>(&extra_sym_4)},
  {"_ZplRK15StringSumHelperPKc",reinterpret_cast<const void*>(&extra_sym_5)},
  {"_ZplRK15StringSumHelperRK6String",reinterpret_cast<const void*>(&extra_sym_6)},
  {"_ZSt20__throw_length_errorPKc",reinterpret_cast<const void*>(&extra_sym_7)},
  {"_ZN6StringC1EOS_",reinterpret_cast<const void*>(&extra_sym_8)},
  {"_ZN6StringC2EOS_",reinterpret_cast<const void*>(&extra_sym_9)},
  {"__adddf3",reinterpret_cast<const void*>(&compiler_sym_0)},
  {"__eqdf2",reinterpret_cast<const void*>(&compiler_sym_1)},
  {"__extendsfdf2",reinterpret_cast<const void*>(&compiler_sym_2)},
  {"__fixdfsi",reinterpret_cast<const void*>(&compiler_sym_3)},
  {"__fixunsdfsi",reinterpret_cast<const void*>(&compiler_sym_4)},
  {"__floatdisf",reinterpret_cast<const void*>(&compiler_sym_5)},
  {"__floatundidf",reinterpret_cast<const void*>(&compiler_sym_6)},
  {"__floatundisf",reinterpret_cast<const void*>(&compiler_sym_7)},
  {"__floatunsidf",reinterpret_cast<const void*>(&compiler_sym_8)},
  {"__gedf2",reinterpret_cast<const void*>(&compiler_sym_9)},
  {"__gtdf2",reinterpret_cast<const void*>(&compiler_sym_10)},
  {"__ledf2",reinterpret_cast<const void*>(&compiler_sym_11)},
  {"__ltdf2",reinterpret_cast<const void*>(&compiler_sym_12)},
  {"__muldf3",reinterpret_cast<const void*>(&compiler_sym_13)},
  {"__nedf2",reinterpret_cast<const void*>(&compiler_sym_14)},
  {"__subdf3",reinterpret_cast<const void*>(&compiler_sym_15)},
  {"__truncdfsf2",reinterpret_cast<const void*>(&compiler_sym_16)},
  {"__udivdi3",reinterpret_cast<const void*>(&compiler_sym_17)},
  {"__umoddi3",reinterpret_cast<const void*>(&compiler_sym_18)},
  {"sscanf",reinterpret_cast<const void*>(&sscanf)},
  {"toupper",reinterpret_cast<const void*>(static_cast<int(*)(int)>(&toupper))},
  {"lroundf",reinterpret_cast<const void*>(&lroundf)},
#if defined(__riscv)
  // General P4 runtime services for native numerical modules. No inference
  // code, model or TensorFlow-specific entry points are exposed here.
  {"__ashldi3",reinterpret_cast<const void*>(&p4_runtime_sym_0)},
  {"__clzdi2",reinterpret_cast<const void*>(&p4_runtime_sym_1)},
  {"__clzsi2",reinterpret_cast<const void*>(&p4_runtime_sym_2)},
  {"__divdf3",reinterpret_cast<const void*>(&p4_runtime_sym_3)},
  {"__divdi3",reinterpret_cast<const void*>(&p4_runtime_sym_4)},
  {"__lshrdi3",reinterpret_cast<const void*>(&p4_runtime_sym_5)},
  {"__assert_func",reinterpret_cast<const void*>(&p4_runtime_sym_6)},
  {"__getreent",reinterpret_cast<const void*>(&p4_runtime_sym_7)},
  {"ceilf",reinterpret_cast<const void*>(static_cast<float(*)(float)>(&::ceilf))},
  {"cos",reinterpret_cast<const void*>(static_cast<double(*)(double)>(&::cos))},
  {"cosf",reinterpret_cast<const void*>(static_cast<float(*)(float)>(&::cosf))},
  {"expf",reinterpret_cast<const void*>(static_cast<float(*)(float)>(&::expf))},
  {"floor",reinterpret_cast<const void*>(static_cast<double(*)(double)>(&::floor))},
  {"floorf",reinterpret_cast<const void*>(static_cast<float(*)(float)>(&::floorf))},
  {"frexp",reinterpret_cast<const void*>(static_cast<double(*)(double,int*)>(&::frexp))},
  {"log1pf",reinterpret_cast<const void*>(static_cast<float(*)(float)>(&::log1pf))},
  {"logf",reinterpret_cast<const void*>(static_cast<float(*)(float)>(&::logf))},
  {"powf",reinterpret_cast<const void*>(static_cast<float(*)(float,float)>(&::powf))},
  {"round",reinterpret_cast<const void*>(static_cast<double(*)(double)>(&::round))},
  {"roundf",reinterpret_cast<const void*>(static_cast<float(*)(float)>(&::roundf))},
  {"sin",reinterpret_cast<const void*>(static_cast<double(*)(double)>(&::sin))},
  {"sqrt",reinterpret_cast<const void*>(static_cast<double(*)(double)>(&::sqrt))},
  {"abort",reinterpret_cast<const void*>(&::abort)},
  {"fputs",reinterpret_cast<const void*>(&::fputs)},
  {"vfprintf",reinterpret_cast<const void*>(&::vfprintf)},
  {"esp_timer_get_time",reinterpret_cast<const void*>(&::esp_timer_get_time)},
#endif
  {"tactula_ha_lookup",reinterpret_cast<const void*>(&deck::nativeHaLookup)},
  {"tactula_ha_subscribe",reinterpret_cast<const void*>(&deck::nativeHaSubscribe)},
  {"tactula_ha_link",reinterpret_cast<const void*>(&deck::haLink)},
  {"tactula_log",reinterpret_cast<const void*>(&moduleLog)},
  // Common runtime imports; no private UI globals or asynchronous callback exports.
  {"_ZN6String11toLowerCaseEv",reinterpret_cast<const void*>(&common_sym_0)},
  {"_ZN6String4trimEv",reinterpret_cast<const void*>(&common_sym_1)},
  {"_ZN6String6concatERKS_",reinterpret_cast<const void*>(&common_sym_2)},
  {"_ZN6StringC1EO15StringSumHelper",reinterpret_cast<const void*>(&common_sym_3)},
  {"_ZN6StringC1Efj",reinterpret_cast<const void*>(&common_sym_4)},
  {"_ZN6StringC1Ehh",reinterpret_cast<const void*>(&common_sym_5)},
  {"_ZN6StringC1Eih",reinterpret_cast<const void*>(&common_sym_6)},
  {"_ZN6StringC1Ejh",reinterpret_cast<const void*>(&common_sym_7)},
  {"_ZN6StringixEj",reinterpret_cast<const void*>(&common_sym_8)},
  {"_ZNK6String10startsWithERKS_",reinterpret_cast<const void*>(&common_sym_9)},
  {"_ZNK6String7indexOfEc",reinterpret_cast<const void*>(&common_sym_10)},
  {"_ZNK6String7indexOfEcj",reinterpret_cast<const void*>(&common_sym_11)},
  {"_ZNK6String9substringEjj",reinterpret_cast<const void*>(&common_sym_12)},
  {"_ZNK6StringixEj",reinterpret_cast<const void*>(&common_sym_13)},
  {"__divsf3",reinterpret_cast<const void*>(&common_sym_14)},
  {"__fixdfdi",reinterpret_cast<const void*>(&common_sym_15)},
  {"__floatdidf",reinterpret_cast<const void*>(&common_sym_16)},
  {"__floatsidf",reinterpret_cast<const void*>(&common_sym_17)},
  {"__errno",reinterpret_cast<const void*>(&common_sym_18)},
#if !defined(__riscv)
  {"__atomic_exchange_1",reinterpret_cast<const void*>(&common_sym_19)},
#endif
  {"strcpy",reinterpret_cast<const void*>(&strcpy)},
  {"strtoull",reinterpret_cast<const void*>(&strtoull)},
  {"strftime",reinterpret_cast<const void*>(&strftime)},
  {"localtime_r",reinterpret_cast<const void*>(&localtime_r)},
  {"time",reinterpret_cast<const void*>(&time)},
  {"esp_random",reinterpret_cast<const void*>(&esp_random)},
  {"isalnum",reinterpret_cast<const void*>(static_cast<int(*)(int)>(&isalnum))},
  // LVGL primitives for synchronous native renderers. No module event callbacks
  // or borrowed module image buffers may be retained by the host yet.
  {"lv_arc_create",reinterpret_cast<const void*>(&lv_arc_create)},
  {"lv_arc_set_value",reinterpret_cast<const void*>(&lv_arc_set_value)},
  {"lv_arc_set_angles",reinterpret_cast<const void*>(&lv_arc_set_angles)},
  {"lv_arc_set_bg_angles",reinterpret_cast<const void*>(&lv_arc_set_bg_angles)},
  {"lv_arc_set_rotation",reinterpret_cast<const void*>(&lv_arc_set_rotation)},
  {"lv_bar_create",reinterpret_cast<const void*>(&lv_bar_create)},
  {"lv_dropdown_create",reinterpret_cast<const void*>(&lv_dropdown_create)},
  {"lv_dropdown_set_options",reinterpret_cast<const void*>(&lv_dropdown_set_options)},
  {"lv_dropdown_set_selected",reinterpret_cast<const void*>(&lv_dropdown_set_selected)},
  {"lv_dropdown_is_open",reinterpret_cast<const void*>(&lv_dropdown_is_open)},
  {"lv_dropdown_get_options",reinterpret_cast<const void*>(&lv_dropdown_get_options)},
  {"lv_dropdown_get_selected",reinterpret_cast<const void*>(&lv_dropdown_get_selected)},
  {"lv_slider_create",reinterpret_cast<const void*>(&lv_slider_create)},
  {"lv_slider_set_value",reinterpret_cast<const void*>(&lv_slider_set_value)},
  {"lv_bar_set_range",reinterpret_cast<const void*>(&lv_bar_set_range)},
  {"lv_bar_set_value",reinterpret_cast<const void*>(&lv_bar_set_value)},
  {"lv_color_hex",reinterpret_cast<const void*>(&lv_color_hex)},
  {"lv_color_mix",reinterpret_cast<const void*>(&lv_color_mix)},
  {"lv_color_white",reinterpret_cast<const void*>(&lv_color_white)},
  {"lv_font_get_line_height",reinterpret_cast<const void*>(&lv_font_get_line_height)},
  {"lv_label_create",reinterpret_cast<const void*>(&lv_label_create)},
  {"lv_label_get_text",reinterpret_cast<const void*>(&lv_label_get_text)},
  {"lv_label_set_long_mode",reinterpret_cast<const void*>(&lv_label_set_long_mode)},
  {"lv_label_set_text",reinterpret_cast<const void*>(&lv_label_set_text)},
  {"lv_keyboard_create",reinterpret_cast<const void*>(&lv_keyboard_create)},
  {"lv_keyboard_set_textarea",reinterpret_cast<const void*>(&lv_keyboard_set_textarea)},
  {"lv_keyboard_set_mode",reinterpret_cast<const void*>(&lv_keyboard_set_mode)},
  {"lv_textarea_create",reinterpret_cast<const void*>(&lv_textarea_create)},
  {"lv_textarea_set_text",reinterpret_cast<const void*>(&lv_textarea_set_text)},
  {"lv_textarea_get_text",reinterpret_cast<const void*>(&lv_textarea_get_text)},
  {"lv_textarea_set_one_line",reinterpret_cast<const void*>(&lv_textarea_set_one_line)},
  {"lv_textarea_set_max_length",reinterpret_cast<const void*>(&lv_textarea_set_max_length)},
  {"lv_textarea_set_placeholder_text",reinterpret_cast<const void*>(&lv_textarea_set_placeholder_text)},
  {"lv_obj_add_flag",reinterpret_cast<const void*>(&lv_obj_add_flag)},
  {"lv_obj_add_state",reinterpret_cast<const void*>(&lv_obj_add_state)},
  {"lv_obj_remove_state",reinterpret_cast<const void*>(&lv_obj_remove_state)},
  {"lv_obj_align",reinterpret_cast<const void*>(&lv_obj_align)},
  {"lv_obj_center",reinterpret_cast<const void*>(&lv_obj_center)},
  {"lv_obj_create",reinterpret_cast<const void*>(&lv_obj_create)},
  {"lv_obj_get_child",reinterpret_cast<const void*>(&lv_obj_get_child)},
  {"lv_obj_get_child_count",reinterpret_cast<const void*>(&lv_obj_get_child_count)},
  {"lv_obj_get_content_height",reinterpret_cast<const void*>(&lv_obj_get_content_height)},
  {"lv_obj_get_content_width",reinterpret_cast<const void*>(&lv_obj_get_content_width)},
  {"lv_obj_get_style_prop",reinterpret_cast<const void*>(&lv_obj_get_style_prop)},
  {"lv_obj_get_coords",reinterpret_cast<const void*>(&lv_obj_get_coords)},
  {"lv_obj_get_scroll_y",reinterpret_cast<const void*>(&lv_obj_get_scroll_y)},
  {"lv_obj_get_scroll_bottom",reinterpret_cast<const void*>(&lv_obj_get_scroll_bottom)},
  {"lv_obj_update_layout",reinterpret_cast<const void*>(&lv_obj_update_layout)},
  {"lv_obj_has_flag",reinterpret_cast<const void*>(&lv_obj_has_flag)},
  {"lv_obj_is_visible",reinterpret_cast<const void*>(&lv_obj_is_visible)},
  {"lv_obj_move_to_index",reinterpret_cast<const void*>(&lv_obj_move_to_index)},
  {"lv_obj_remove_flag",reinterpret_cast<const void*>(&lv_obj_remove_flag)},
  {"lv_obj_remove_style_all",reinterpret_cast<const void*>(&lv_obj_remove_style_all)},
  {"lv_obj_set_flex_align",reinterpret_cast<const void*>(&lv_obj_set_flex_align)},
  {"lv_obj_set_flex_flow",reinterpret_cast<const void*>(&lv_obj_set_flex_flow)},
  {"lv_obj_set_flex_grow",reinterpret_cast<const void*>(&lv_obj_set_flex_grow)},
  {"lv_obj_set_height",reinterpret_cast<const void*>(&lv_obj_set_height)},
  {"lv_obj_set_layout",reinterpret_cast<const void*>(&lv_obj_set_layout)},
  {"lv_obj_set_pos",reinterpret_cast<const void*>(&lv_obj_set_pos)},
  {"lv_obj_set_size",reinterpret_cast<const void*>(&lv_obj_set_size)},
  {"lv_obj_set_scroll_dir",reinterpret_cast<const void*>(&lv_obj_set_scroll_dir)},
  {"lv_obj_set_scrollbar_mode",reinterpret_cast<const void*>(&lv_obj_set_scrollbar_mode)},
  {"lv_obj_scroll_to_y",reinterpret_cast<const void*>(&lv_obj_scroll_to_y)},
  {"lv_obj_set_style_arc_color",reinterpret_cast<const void*>(&lv_obj_set_style_arc_color)},
  {"lv_obj_set_style_arc_opa",reinterpret_cast<const void*>(&lv_obj_set_style_arc_opa)},
  {"lv_obj_set_style_arc_rounded",reinterpret_cast<const void*>(&lv_obj_set_style_arc_rounded)},
  {"lv_obj_set_style_arc_width",reinterpret_cast<const void*>(&lv_obj_set_style_arc_width)},
  {"lv_obj_set_style_bg_color",reinterpret_cast<const void*>(&lv_obj_set_style_bg_color)},
  {"lv_obj_set_style_bg_grad_color",reinterpret_cast<const void*>(&lv_obj_set_style_bg_grad_color)},
  {"lv_obj_set_style_bg_grad_dir",reinterpret_cast<const void*>(&lv_obj_set_style_bg_grad_dir)},
  {"lv_obj_set_style_bg_opa",reinterpret_cast<const void*>(&lv_obj_set_style_bg_opa)},
  {"lv_obj_set_style_border_color",reinterpret_cast<const void*>(&lv_obj_set_style_border_color)},
  {"lv_obj_set_style_border_opa",reinterpret_cast<const void*>(&lv_obj_set_style_border_opa)},
  {"lv_obj_set_style_border_width",reinterpret_cast<const void*>(&lv_obj_set_style_border_width)},
  {"lv_obj_set_style_clip_corner",reinterpret_cast<const void*>(&lv_obj_set_style_clip_corner)},
  {"lv_obj_set_style_pad_bottom",reinterpret_cast<const void*>(&lv_obj_set_style_pad_bottom)},
  {"lv_obj_set_style_pad_column",reinterpret_cast<const void*>(&lv_obj_set_style_pad_column)},
  {"lv_obj_set_style_pad_left",reinterpret_cast<const void*>(&lv_obj_set_style_pad_left)},
  {"lv_obj_set_style_pad_right",reinterpret_cast<const void*>(&lv_obj_set_style_pad_right)},
  {"lv_obj_set_style_pad_row",reinterpret_cast<const void*>(&lv_obj_set_style_pad_row)},
  {"lv_obj_set_style_pad_top",reinterpret_cast<const void*>(&lv_obj_set_style_pad_top)},
  {"lv_obj_set_style_radius",reinterpret_cast<const void*>(&lv_obj_set_style_radius)},
  {"lv_obj_set_style_shadow_color",reinterpret_cast<const void*>(&lv_obj_set_style_shadow_color)},
  {"lv_obj_set_style_shadow_opa",reinterpret_cast<const void*>(&lv_obj_set_style_shadow_opa)},
  {"lv_obj_set_style_shadow_width",reinterpret_cast<const void*>(&lv_obj_set_style_shadow_width)},
  {"lv_obj_set_style_text_align",reinterpret_cast<const void*>(&lv_obj_set_style_text_align)},
  {"lv_obj_set_style_text_color",reinterpret_cast<const void*>(&lv_obj_set_style_text_color)},
  {"lv_obj_set_style_text_font",reinterpret_cast<const void*>(&lv_obj_set_style_text_font)},
  {"lv_obj_set_style_text_opa",reinterpret_cast<const void*>(&lv_obj_set_style_text_opa)},
  {"lv_obj_set_width",reinterpret_cast<const void*>(&lv_obj_set_width)},
  {"lv_pct",reinterpret_cast<const void*>(&lv_pct)},
  {"lv_image_create",reinterpret_cast<const void*>(&lv_image_create)},
  {"lv_image_set_scale",reinterpret_cast<const void*>(&lv_image_set_scale)},
  {nullptr,nullptr}
};
uintptr_t resolve(const char* name) {
  if (!name || !active) return 0;
  if (!strcmp(name,"__dso_handle")) return reinterpret_cast<uintptr_t>(&active->dsoToken);
  for (const auto* e=exports;e->name;++e)
    if (!strcmp(e->name,name)) return reinterpret_cast<uintptr_t>(e->sym);
  strlcpy(active->missing,name,sizeof(active->missing));
  debugSerial.printf("Native unresolved import: %s\n",name);
  return 0;
}
}
void nativeRuntimeSelect(NativeRuntimeContext* context) {
  active=context;
  activeOwner.store(context?xTaskGetCurrentTaskHandle():nullptr,std::memory_order_release);
  if (context) elf_set_symbol_resolver(resolve); else elf_reset_symbol_resolver();
}
void nativeRuntimeSelectWorker(NativeRuntimeContext* context,unsigned slot){
  if(slot>=2)return;
  workerContext[slot]=context;
  workerOwner[slot].store(context?xTaskGetCurrentTaskHandle():nullptr,std::memory_order_release);
}
void nativeRuntimeFinalize(NativeRuntimeContext& context) {
  nativeRuntimeSelect(&context);
  while(context.count) { const auto d=context.dtors[--context.count]; d.fn(d.arg); }
}
#endif
