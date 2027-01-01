#pragma once
#include <cstdlib>
constexpr int MALLOC_CAP_INTERNAL = 4, MALLOC_CAP_SPIRAM = 1, MALLOC_CAP_8BIT = 2;
inline bool failHeapAllocation = false;
inline size_t heap_caps_get_free_size(int) { return 40000; }
inline size_t heap_caps_get_largest_free_block(int) { return 20000; }
inline void *heap_caps_calloc(size_t count, size_t size, int) {
  return failHeapAllocation ? nullptr : std::calloc(count, size);
}
