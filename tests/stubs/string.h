#pragma once
#include_next <string.h>
static inline size_t strlcpy(char *dest, const char *src, size_t size) {
    size_t length = strlen(src);
    if (size) { size_t copy = length < size - 1 ? length : size - 1; memcpy(dest, src, copy); dest[copy] = 0; }
    return length;
}
