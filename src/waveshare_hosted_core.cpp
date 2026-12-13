// Keep ESP-Hosted SDIO/RPC worker tasks on the network core rather than
// allowing unpinned high-priority workers to preempt the display pipeline.
// Match the task-name affinity approach used by TouchDeck for this board.
#if defined(BOARD_IS_WAVESHARE_7B)
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <cstring>
extern "C" BaseType_t __real_xTaskCreatePinnedToCore(TaskFunction_t fn,
    const char* const name, const uint32_t stack, void* const arg,
    UBaseType_t priority, TaskHandle_t* const out, const BaseType_t core);
extern "C" BaseType_t __wrap_xTaskCreatePinnedToCore(TaskFunction_t fn,
    const char* const name, const uint32_t stack, void* const arg,
    UBaseType_t priority, TaskHandle_t* const out, const BaseType_t core) {
  const bool hosted = name && (!strncmp(name,"sdio_",5) || !strncmp(name,"rpc_",4));
  return __real_xTaskCreatePinnedToCore(fn,name,stack,arg,priority,out,
      hosted && core == tskNO_AFFINITY ? 0 : core);
}
#endif
