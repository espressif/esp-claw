#pragma once
#include <stdint.h>
uint32_t esp_random(void);

#include <stddef.h>
void esp_fill_random(void *bytes, size_t size);
