#pragma once
#include "esp_err.h"
#define ESP_GOTO_ON_ERROR(expression, label, tag, ...) do { (void)(tag); ret = (expression); if (ret != ESP_OK) goto label; } while (0)
