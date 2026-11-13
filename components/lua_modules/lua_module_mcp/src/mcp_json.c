// Validate SDK JSON before its cJSON parser allocates a tree.
#include "mcp_transport.h"
#include <string.h>

#define MCP_JSON_MAX_DEPTH 16
#define MCP_JSON_MAX_TOKENS 4096

cJSON *lua_mcp_parse_json(const char *text, size_t length)
{
    if (!text || !length || length > LUA_MCP_MAX_RESPONSE_BYTES || memchr(text, 0, length)) return NULL;
    unsigned depth = 0, tokens = 0;
    bool quoted = false;
    for (size_t i = 0; i < length; ++i) {
        char c = text[i];
        if (quoted && c == '\\' && i + 1 < length) {
            if (length - i >= 6 && !memcmp(text + i + 1, "u0000", 5)) return NULL;
            ++i;
        } else if (c == '"') quoted = !quoted;
        else if (!quoted) {
            if (c == '[' || c == '{') { if (++depth > MCP_JSON_MAX_DEPTH || ++tokens > MCP_JSON_MAX_TOKENS) return NULL; }
            else if (c == ']' || c == '}') { if (!depth) return NULL; --depth; }
            else if (c == ':' || c == ',') { if (++tokens > MCP_JSON_MAX_TOKENS) return NULL; }
        }
    }
    if (quoted || depth) return NULL;
    const char *end = NULL;
    cJSON *value = cJSON_ParseWithLengthOpts(text, length, &end, false);
    if (!value || !end) { cJSON_Delete(value); return NULL; }
    while ((size_t)(end - text) < length && (*end == ' ' || *end == '\n' || *end == '\r' || *end == '\t')) ++end;
    if ((size_t)(end - text) != length) { cJSON_Delete(value); return NULL; }
    return value;
}
