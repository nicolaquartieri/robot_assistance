#pragma once
#include <Arduino.h>
#include <esp_heap_caps.h>

// mbedTLS in this core allocates from INTERNAL RAM only (CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC) and wants
// two ~16.7 KB buffers (input and output record) plus handshake scratch. That is a hard floor: below it a
// handshake cannot succeed, and trying anyway only fragments the heap further and prints
// "SSL - Memory allocation failed (-32512)". Returns true when a handshake has a chance.
namespace TlsMem {
constexpr size_t MIN_FREE = 34 * 1024;
constexpr size_t MIN_BLOCK = 17 * 1024;

inline size_t freeKb() { return heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024; }
inline size_t largestKb() { return heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024; }
inline bool enough() {
  return heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >= MIN_FREE && heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) >= MIN_BLOCK;
}
}  // namespace TlsMem
