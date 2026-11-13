#pragma once
#include <stdbool.h>
#include <stddef.h>
bool lua_http_url_allowed(const char *url, const char *allowlist);
bool lua_http_same_origin(const char *first, const char *second);
bool lua_http_resolve_redirect(const char *base, const char *location, char *output, size_t size);
