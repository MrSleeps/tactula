#pragma once
#include <stdint.h>

// Boot-lifetime diagnostics; safe to read from the MQTT worker.
uint32_t heapAllocationFailureCount();
const char* resetReasonName();
