#pragma once
#include <stddef.h>
#define MALLOC_CAP_8BIT 1
#ifdef __cplusplus
extern "C" {
#endif
size_t heap_caps_get_largest_free_block(unsigned caps);
#ifdef __cplusplus
}
#endif
