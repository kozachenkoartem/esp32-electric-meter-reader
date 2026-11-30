#pragma once
#include <stdio.h>
#define ESP_LOGW(tag,format,...) do { if (0) printf(format, __VA_ARGS__); } while (0)
