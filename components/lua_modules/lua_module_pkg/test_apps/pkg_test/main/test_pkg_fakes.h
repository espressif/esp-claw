/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_pkg.h"

#define FAKE_SERVER_URL   "https://store.test"
#define FAKE_FILES_URL    "https://files.test"
#define FAKE_BUILTIN_ID   "builtin_app"
#define FAKE_MAX_RELEASES 4
#define FAKE_PATH_BYTES   256
#define FAKE_ROOT_BYTES   128
#define FAKE_MAX_PROJECTS 4
#define FAKE_MAX_VERSIONS 8
#define FAKE_ID_BYTES     32
#define FAKE_TOKEN        "0123456789abcdef"
#define FAKE_USER_CODE    "ABCD-EFGH"
#define FAKE_ACCOUNT      "tester"

// One published package version served by the fake store.
typedef struct {
    char id[CLAW_PKG_ID_MAX_LEN + 1];
    char version_id[32];
    char version[16];
    uint8_t *bundle;
    size_t size;
    char sha256[CLAW_BUNDLE_SHA256_HEX_LEN + 1];
} fake_release_t;

typedef struct {
    char kind[8];
    char slug[CLAW_PKG_ID_MAX_LEN + 1];
} fake_project_t;

// Author version; its index names the project, upload and version ids.
typedef struct {
    size_t project;
    char version[CLAW_PKG_VERSION_SIZE];
    char notes[64];
    bool uploaded;
    bool submitted;
} fake_version_t;

// In-memory Skills Lab server reached through the package transport interface.
typedef struct {
    fake_release_t releases[FAKE_MAX_RELEASES];
    size_t count;
    const char *auth_answers; // Token poll answers in turn: P pending, A approve, D deny, E expire
    unsigned auth_polls;
    bool revoked;
    fake_project_t projects[FAKE_MAX_PROJECTS];
    size_t project_count;
    fake_version_t versions[FAKE_MAX_VERSIONS];
    size_t version_count;
    unsigned upload_busy;      // Answer this many uploads with 503 UPLOAD_BUSY
    bool lose_upload_response; // One-shot: store the next upload, then drop the connection
    bool review_limit;         // Answer submissions with 409 PROJECT_REVIEW_LIMIT
    unsigned upload_requests;
    uint8_t *uploaded;         // Body of the last accepted upload
    size_t uploaded_size;
    size_t drop_after;  // One-shot: the next bundle response fails after this many body bytes
    bool ignore_range;  // Answer ranged bundle requests with the whole body
    bool corrupt;       // Flip one bundle byte in transit
    unsigned bundle_requests;
    unsigned ranged_requests;
} fake_server_t;

// Directory-backed installer whose packages live in root/<id>.
typedef struct {
    char root[FAKE_ROOT_BYTES];
    bool busy;
    bool fail_recover;
    unsigned recovers;
} fake_store_t;

void fake_path(char *out, size_t size, const char *relative);
void fake_write_file(const char *path, const char *text);
void fake_server_publish(fake_server_t *server, const char *id, const char *version_id, const char *version,
                         const char *source_dir);
void fake_server_clear(fake_server_t *server);
claw_pkg_transport_t fake_server_transport(fake_server_t *server);
claw_pkg_installer_t fake_store_installer(fake_store_t *store);
void fake_pack(const char *directory, uint8_t **out, size_t *size);
esp_err_t fake_dir_revision(const char *directory, char out[CLAW_PKG_REVISION_SIZE]);
