#pragma once
#define CONFIG_IDF_TARGET "host"
typedef struct {unsigned revision,cores;} esp_chip_info_t;
static inline void esp_chip_info(esp_chip_info_t *info) {*info=(esp_chip_info_t){.revision=1,.cores=2};}
