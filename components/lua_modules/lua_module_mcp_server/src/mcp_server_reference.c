/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Read only files enumerated by the firmware-generated reference catalogue.
#include "mcp_server_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_paths.h"
#include "claw_json.h"
#define REFERENCE_INDEX_MAX_BYTES (128 * 1024)
#define REFERENCE_PAGE_ITEMS 16
#define REFERENCE_INDEX_PATH "skills/builtin_lua_modules/scripts/reference_index.json"
#define REFERENCE_SECTIONS_PATH "skills/builtin_lua_modules/scripts/reference_sections.jsonl"
static const char *field(const cJSON *item, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, key));
}

static FILE *open_reference(const char *relative)
{
    char *path = NULL;
    const char *root = claw_paths_get(CLAW_PATH_SYSTEM);
    if (!root || asprintf(&path, "%s/%s", root, relative) < 0) {
        return NULL;
    }
    FILE *file = fopen(path, "rb");
    free(path);
    return file;
}

static char *read_index(void)
{
    char *data = NULL;
    FILE *file = open_reference(REFERENCE_INDEX_PATH);
    if (!file) {
        return NULL;
    }
    long bytes = -1;
    if (!fseek(file, 0, SEEK_END)) {
        bytes = ftell(file);
    }
    if (bytes >= 0 && bytes <= REFERENCE_INDEX_MAX_BYTES && !fseek(file, 0, SEEK_SET)) {
        data = malloc((size_t)bytes + 1);
    }
    bool ok = data && fread(data, 1, (size_t)bytes, file) == (size_t)bytes && !ferror(file);
    if (fclose(file)) {
        ok = false;
    }
    if (!ok) {
        free(data);
        return NULL;
    }
    data[bytes] = 0;
    return data;
}

static bool relative_safe(const char *path)
{
    if (!path || !path[0] || path[0] == '/' || strchr(path, '\\')) {
        return false;
    }
    const char *part = path;
    while (*part) {
        size_t size = strcspn(part, "/");
        if (!size || part[size - 1] == '.' || part[size - 1] == ' ' || memchr(part, '~', size)) {
            return false;
        }
        part += size;
        if (*part) {
            ++part;
        }
    }
    return true;
}

static cJSON *read_sections(const cJSON *entry)
{
    const cJSON *start = cJSON_GetObjectItemCaseSensitive(entry, "sections_offset");
    const cJSON *length = cJSON_GetObjectItemCaseSensitive(entry, "sections_bytes");
    if (!cJSON_IsNumber(start) || !cJSON_IsNumber(length) || start->valueint < 0 ||
            length->valueint <= 0 || length->valueint > MCP_SERVER_CHUNK_BYTES) {
        return NULL;
    }
    FILE *file = open_reference(REFERENCE_SECTIONS_PATH);
    if (!file) {
        return NULL;
    }
    size_t bytes = length->valueint;
    char *buffer = malloc(bytes);
    bool ok = buffer && !fseek(file, start->valueint, SEEK_SET) && fread(buffer, 1, bytes, file) == bytes;
    if (fclose(file)) {
        ok = false;
    }
    cJSON *sections = ok ? claw_json_parse_bounded(buffer, bytes, MCP_SERVER_CHUNK_BYTES) : NULL;
    free(buffer);
    if (!cJSON_IsArray(sections)) {
        cJSON_Delete(sections);
        return NULL;
    }
    return sections;
}

static cJSON *read_reference(const cJSON *entry, const cJSON *section, size_t offset, size_t maximum)
{
    const char *relative = field(entry, "path");
    FILE *file = relative_safe(relative) ? open_reference(relative) : NULL;
    if (!file) {
        return claw_mcp_tool_error("not_found", "Reference file is unavailable");
    }
    long total = -1;
    if (!fseek(file, 0, SEEK_END)) {
        total = ftell(file);
    }
    long start = 0, length = total;
    if (section) {
        start = cJSON_GetObjectItemCaseSensitive(section, "offset")->valueint;
        length = cJSON_GetObjectItemCaseSensitive(section, "bytes")->valueint;
    }
    bool ok = total >= 0 && start >= 0 && start <= total && length >= 0 && length <= total - start &&
              offset <= (size_t)length && !fseek(file, start + (long)offset, SEEK_SET);
    size_t requested = ok && (size_t)length - offset < maximum ? (size_t)length - offset : maximum;
    char *buffer = ok ? malloc(requested + 1) : NULL;
    ok = buffer != NULL;
    size_t read = ok ? fread(buffer, 1, requested, file) : 0;
    ok = ok && read == requested && !ferror(file);
    if (fclose(file)) {
        ok = false;
    }
    cJSON *value = ok ? cJSON_Duplicate(entry, true) : NULL;
    if (value) {
        size_t complete = claw_mcp_utf8_prefix(buffer, read);
        if (read && !complete) {
            free(buffer);
            cJSON_Delete(value);
            return claw_mcp_tool_error("invalid_range", "Use a UTF-8 boundary and max_bytes >= 4");
        }
        read = complete;
        buffer[read] = 0;
        ok = cJSON_AddStringToObject(value, "text", buffer) && cJSON_AddNumberToObject(value, "next_offset", offset + read) &&
             cJSON_AddBoolToObject(value, "has_more", offset + read < (size_t)length);
        if (section) {
            cJSON *metadata = cJSON_Duplicate(section, true);
            if (!metadata || !cJSON_AddItemToObject(value, "section", metadata)) {
                cJSON_Delete(metadata);
                ok = false;
            }
        }
    }
    free(buffer);
    if (!ok || !value) {
        cJSON_Delete(value);
        return claw_mcp_tool_error("read_failed", "Invalid reference range or no memory");
    }
    return value;
}

static cJSON *read_entry(const cJSON *entry, const char *section_id, bool section_list, size_t offset, size_t maximum)
{
    if (!section_id && !section_list) {
        return read_reference(entry, NULL, offset, maximum);
    }
    cJSON *sections = read_sections(entry);
    if (section_list) {
        cJSON *result = cJSON_Duplicate(entry, true);
        if (!sections) {
            sections = cJSON_CreateArray();
        }
        if (!result || !sections || !cJSON_AddItemToObject(result, "sections", sections)) {
            cJSON_Delete(result);
            cJSON_Delete(sections);
            return NULL;
        }
        return result;
    }
    const cJSON *section;
    cJSON *result = NULL;
    cJSON_ArrayForEach(section, sections) {
        const char *id = field(section, "id");
        if (id && !strcmp(id, section_id) && cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(section, "offset")) &&
                cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(section, "bytes"))) {
            result = read_reference(entry, section, offset, maximum);
            break;
        }
    }
    cJSON_Delete(sections);
    return result ? result : claw_mcp_tool_error("section_not_found", "Use kind=sections to list the document's section ids");
}

cJSON *claw_mcp_reference_query(const cJSON *args, size_t default_maximum)
{
    char *data = read_index();
    cJSON *index = data ? claw_json_parse_bounded(data, strlen(data), REFERENCE_INDEX_MAX_BYTES) : NULL;
    free(data);
    if (!index) {
        return claw_mcp_tool_error("unavailable", "Firmware reference catalogue is absent; update SYSTEM with this firmware");
    }
    const char *module = field(args, "module"), *kind = field(args, "kind"), *path = field(args, "path");
    const cJSON *position = cJSON_GetObjectItemCaseSensitive(args, "offset"), *limit = cJSON_GetObjectItemCaseSensitive(args, "max_bytes");
    size_t offset = position ? (size_t)position->valuedouble : 0, maximum = limit ? (size_t)limit->valuedouble : default_maximum;
    const char *section = field(args, "section");
    bool section_list = kind && !strcmp(kind, "sections");
    if (section_list || (section && !kind)) {
        kind = "doc";
    }
    bool listing = kind && !strcmp(kind, "index");
    cJSON *value = listing ? cJSON_CreateObject() : NULL;
    cJSON *entries = value ? cJSON_AddArrayToObject(value, "references") : NULL;
    const cJSON *entry, *all = cJSON_GetObjectItemCaseSensitive(index, "references");
    size_t matched = 0, count = 0;
    bool has_more = false;
    cJSON_ArrayForEach(entry, all) {
        const char *entry_module = field(entry, "module"), *entry_kind = field(entry, "kind"), *entry_path = field(entry, "path");
        if (!entry_module || !entry_kind || !entry_path || (module && strcmp(module, entry_module))) {
            continue;
        }
        if (listing) {
            if (matched++ < offset) {
                continue;
            }
            if (count == REFERENCE_PAGE_ITEMS) {
                has_more = true;
                break;
            }
            cJSON *copy = cJSON_Duplicate(entry, true);
            if (!entries || !copy) {
                cJSON_Delete(copy);
                cJSON_Delete(value);
                value = NULL;
                break;
            }
            cJSON_AddItemToArray(entries, copy); ++count;
        } else if ((!kind || !strcmp(kind, entry_kind)) && (path ? !strcmp(path, entry_path) : module != NULL)) {
            value = read_entry(entry, section, section_list, offset, maximum); break;
        }
    }
    if (listing && value) {
        cJSON_AddNumberToObject(value, "next_offset", offset + count);
        cJSON_AddBoolToObject(value, "has_more", has_more);
        cJSON_AddStringToObject(value, "note", "Catalogue includes compiled documentation. Use lua.modules for actual availability; examples are read, never auto-executed.");
    }
    cJSON_Delete(index);
    return value ? value : claw_mcp_tool_error("not_found", "Select a module or an exact path from kind=index");
}

cJSON *claw_mcp_references(claw_mcp_server_handle_t server, const cJSON *args)
{
    (void)server;
    return claw_mcp_reference_query(args, MCP_SERVER_CHUNK_BYTES);
}
