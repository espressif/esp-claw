/* SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0 */

#include "audio_url.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool prefix_match_nocase(const char *str, const char *prefix)
{
    size_t len = strlen(prefix);
    return str && strncasecmp(str, prefix, len) == 0;
}

bool audio_url_is_http(const char *uri)
{
    return prefix_match_nocase(uri, "http://") || prefix_match_nocase(uri, "https://");
}

bool audio_url_is_https(const char *uri)
{
    return prefix_match_nocase(uri, "https://");
}

bool audio_url_parse_origin(const char *url, char *scheme, size_t scheme_len,
                            char *host, size_t host_len, int *out_port,
                            const char **out_rest)
{
    if (!url) {
        return false;
    }
    const char *sep = strstr(url, "://");
    if (!sep) {
        return false;
    }
    size_t slen = (size_t)(sep - url);
    if (slen == 0 || slen >= scheme_len) {
        return false;
    }
    for (size_t i = 0; i < slen; i++) {
        scheme[i] = (char)tolower((unsigned char)url[i]);
    }
    scheme[slen] = '\0';

    const char *auth = sep + 3;
    const char *path = auth + strcspn(auth, "/?#");
    const char *at = memchr(auth, '@', (size_t)(path - auth));
    const char *host_start = at ? at + 1 : auth;
    const char *host_end = path;
    int port = strcmp(scheme, "https") == 0 ? 443 : 80;

    if (*host_start == '[') {
        const char *rb = memchr(host_start, ']', (size_t)(path - host_start));
        if (!rb) {
            return false;
        }
        host_end = rb + 1;
        if (host_end < path && *host_end == ':') {
            port = atoi(host_end + 1);
        }
    } else {
        const char *colon = memchr(host_start, ':', (size_t)(path - host_start));
        if (colon) {
            host_end = colon;
            port = atoi(colon + 1);
        }
    }
    size_t hlen = (size_t)(host_end - host_start);
    if (hlen == 0 || hlen >= host_len) {
        return false;
    }
    for (size_t i = 0; i < hlen; i++) {
        host[i] = (char)tolower((unsigned char)host_start[i]);
    }
    host[hlen] = '\0';
    *out_port = port;
    if (out_rest) {
        *out_rest = path;
    }
    return true;
}

bool audio_url_same_origin(const char *a, const char *b)
{
    char sa[16], sb[16], ha[128], hb[128];
    int pa = 0, pb = 0;
    if (!audio_url_parse_origin(a, sa, sizeof(sa), ha, sizeof(ha), &pa, NULL) ||
            !audio_url_parse_origin(b, sb, sizeof(sb), hb, sizeof(hb), &pb, NULL)) {
        return false;
    }
    return strcmp(sa, sb) == 0 && strcmp(ha, hb) == 0 && pa == pb;
}

char *audio_url_resolve_location(const char *base, const char *location)
{
    if (!base || !location || !location[0]) {
        return NULL;
    }
    if (audio_url_is_http(location)) {
        return strdup(location);
    }
    char scheme[16], host[128];
    int port = 0;
    const char *base_path = NULL;
    if (!audio_url_parse_origin(base, scheme, sizeof(scheme), host, sizeof(host), &port, &base_path)) {
        return NULL;
    }
    size_t prefix_len = (size_t)(base_path - base);
    if (location[0] == '/' && location[1] == '/') {
        char *out = malloc(strlen(scheme) + 1 + strlen(location) + 1);
        if (!out) {
            return NULL;
        }
        sprintf(out, "%s:%s", scheme, location);
        return out;
    }
    if (location[0] == '/') {
        char *out = malloc(prefix_len + strlen(location) + 1);
        if (!out) {
            return NULL;
        }
        memcpy(out, base, prefix_len);
        strcpy(out + prefix_len, location);
        return out;
    }
    const char *path_end = base_path + strcspn(base_path, "?#");
    const char *last_slash = NULL;
    for (const char *p = base_path; p < path_end; p++) {
        if (*p == '/') {
            last_slash = p;
        }
    }
    size_t dir_len = last_slash ? (size_t)(last_slash - base + 1) : prefix_len;
    bool need_slash = !last_slash;
    char *out = malloc(dir_len + (need_slash ? 1U : 0U) + strlen(location) + 1);
    if (!out) {
        return NULL;
    }
    memcpy(out, base, dir_len);
    size_t pos = dir_len;
    if (need_slash) {
        out[pos++] = '/';
    }
    strcpy(out + pos, location);
    return out;
}
