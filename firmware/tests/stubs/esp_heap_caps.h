#pragma once
#include <cstdlib>
constexpr int MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;
inline bool failHeapAllocation = false;
inline void *heap_caps_calloc(size_t count, size_t size, int) {
  return failHeapAllocation ? nullptr : std::calloc(count, size);
}
