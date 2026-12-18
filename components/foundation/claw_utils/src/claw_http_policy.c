/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Strict URL authority parsing shared by request admission and each redirect.
#include "claw_http_policy.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    const char *host;
    size_t host_length;
    size_t origin_length;
    unsigned port;
    bool tls;
} http_origin_t;

static bool http_origin(const char *url, http_origin_t *out)
{
    if (!url) {
        return false;
    }
    const char *authority;
    if (!strncasecmp(url, "https://", 8)) {
        authority = url + 8;
        out->tls = true;
        out->port = 443;
    } else if (!strncasecmp(url, "http://", 7)) {
        authority = url + 7;
        out->tls = false;
        out->port = 80;
    } else {
        return false;
    }
    for (const char *p = url; *p; ++p) {
        if ((unsigned char) * p <= 32 || *p == '\\' || (unsigned char) * p == 127) {
            return false;
        }
    }
    const char *end = authority + strcspn(authority, "/?#");
    if (authority == end || memchr(authority, '@', (size_t)(end - authority))) {
        return false;
    }
    const char *port = NULL;
    if (*authority == '[') {
        const char *close = memchr(authority, ']', (size_t)(end - authority));
        if (!close || close == authority + 1) {
            return false;
        }
        out->host = authority + 1; out->host_length = close - out->host;
        if (close + 1 != end) {
            if (close[1] != ':') {
                return false;
            } port = close + 2;
        }
    } else {
        const char *colon = memchr(authority, ':', (size_t)(end - authority));
        out->host = authority; out->host_length = (colon ? colon : end) - authority;
        if (colon) {
            port = colon + 1;
        }
        for (size_t i = 0; i < out->host_length; ++i) {
            unsigned char c = out->host[i];
            if (!isalnum(c) && c != '.' && c != '-' && c != '_') {
                return false;
            }
        }
    }
    if (!out->host_length) {
        return false;
    }
    if (port) {
        if (port == end) {
            return false;
        }
        unsigned number = 0;
        for (const char *p = port; p < end; ++p) {
            if (!isdigit((unsigned char) * p) || number > 6553) {
                return false;
            }
            number = number * 10 + (unsigned)(*p - '0');
        }
        if (!number || number > 65535) {
            return false;
        }
        out->port = number;
    }
    out->origin_length = end - url;
    return true;
}

static bool host_matches(const http_origin_t *origin, const char *token, size_t length)
{
    if (length == 1 && token[0] == '*') {
        return true;
    }
    bool subdomains = length > 1 && token[0] == '.';
    if (length > 2 && token[0] == '*' && token[1] == '.') {
        ++token;
        --length;
        subdomains = true;
    }
    if (subdomains) {
        ++token; --length;
        if (origin->host_length > length && origin->host[origin->host_length - length - 1] == '.' &&
                !strncasecmp(origin->host + origin->host_length - length, token, length)) {
            return true;
        }
    }
    if (length > 2 && token[0] == '[' && token[length - 1] == ']') {
        ++token;
        length -= 2;
    }
    return length == origin->host_length && !strncasecmp(origin->host, token, length);
}

bool claw_http_url_allowed(const char *url, const char *allowlist)
{
    http_origin_t origin;
    if (!http_origin(url, &origin) || !allowlist) {
        return false;
    }
    for (const char *p = allowlist; *p;) {
        const char *end = strchr(p, ',');
        if (!end) {
            end = p + strlen(p);
        }
        const char *next = *end ? end + 1 : end;
        while (p < end && isspace((unsigned char) * p)) {
            ++p;
        }
        while (end > p && isspace((unsigned char)end[-1])) {
            --end;
        }
        if (host_matches(&origin, p, (size_t)(end - p))) {
            return true;
        }
        p = next;
    }
    return false;
}

bool claw_http_same_origin(const char *first, const char *second)
{
    http_origin_t a, b;
    return http_origin(first, &a) && http_origin(second, &b) && a.tls == b.tls && a.port == b.port &&
           a.host_length == b.host_length && !strncasecmp(a.host, b.host, a.host_length);
}

bool claw_http_resolve_redirect(const char *base, const char *location, char *output, size_t size)
{
    http_origin_t origin;
    if (!http_origin(base, &origin) || !location || !location[0]) {
        return false;
    }
    int length;
    if (!strncasecmp(location, "http://", 7) || !strncasecmp(location, "https://", 8)) {
        length = snprintf(output, size, "%s", location);
    } else if (!strncmp(location, "//", 2)) {
        length = snprintf(output, size, "%s:%s", origin.tls ? "https" : "http", location);
    } else if (strcspn(location, ":/?#") < strlen(location) && location[strcspn(location, ":/?#")] == ':') {
        return false;
    } else if (*location == '/') {
        length = snprintf(output, size, "%.*s%s", (int)origin.origin_length, base, location);
    } else {
        size_t end = strcspn(base, *location == '#' ? "#" : "?#");
        if (*location != '?' && *location != '#') {
            while (end > origin.origin_length && base[end - 1] != '/') {
                --end;
            }
        }
        length = snprintf(output, size, "%.*s%s%s", (int)end, base, end == origin.origin_length ? "/" : "", location);
    }
    http_origin_t target;
    return length > 0 && (size_t)length < size && http_origin(output, &target) && (!origin.tls || target.tls);
}
