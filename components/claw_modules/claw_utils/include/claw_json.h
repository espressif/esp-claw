// Bounded native JSON trees: depth 16, token separators/containers 4096; valid UTF-8, no embedded NUL.
#pragma once
#include <stddef.h>
#include "cJSON.h"
cJSON *claw_json_parse_bounded(const char *text, size_t length, size_t max_bytes);
