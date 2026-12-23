/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "http_server_priv.h"

#include <stdio.h>
#include <stdlib.h>

#include "esp_log.h"

static const char *TAG = "http_assets";

static esp_err_t send_system_asset(httpd_req_t *req, const char *rel_path, const char *content_type, bool gzipped)
{
    http_server_ctx_t *ctx = http_server_ctx();
    char full_path[HTTP_SERVER_PATH_MAX];
    int written = snprintf(full_path, sizeof(full_path), "%s/web/%s", ctx->system_base_path, rel_path);
    if (written <= 0 || (size_t)written >= sizeof(full_path)) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Asset path too long");
    }

    FILE *fp = fopen(full_path, "rb");
    if (!fp) {
        ESP_LOGE(TAG, "Missing web asset: %s", full_path);
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "Web UI asset unavailable on system partition");
    }

    char *buf = http_server_alloc_scratch_buffer();
    if (!buf) {
        fclose(fp);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Out of memory");
    }

    httpd_resp_set_type(req, content_type);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, max-age=0");
    httpd_resp_set_hdr(req, "Pragma", "no-cache");
    if (gzipped) {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");
    }

    esp_err_t err = ESP_OK;
    size_t read_bytes = 0;
    while ((read_bytes = fread(buf, 1, HTTP_SERVER_SCRATCH_SIZE, fp)) > 0) {
        err = httpd_resp_send_chunk(req, buf, (ssize_t)read_bytes);
        if (err != ESP_OK) {
            break;
        }
    }
    if (err == ESP_OK && ferror(fp)) {
        ESP_LOGE(TAG, "Read failed for web asset: %s", full_path);
        err = ESP_FAIL;
    }
    if (err == ESP_OK) {
        err = httpd_resp_send_chunk(req, NULL, 0);
    }

    free(buf);
    buf = NULL;
    fclose(fp);
    return err;
}

static esp_err_t favicon_handler(httpd_req_t *req)
{
    return send_system_asset(req, "favicon.ico", "image/x-icon", false);
}

static esp_err_t index_handler(httpd_req_t *req)
{
    return send_system_asset(req, "index.html.gz", "text/html; charset=utf-8", true);
}

esp_err_t http_server_register_assets_routes(httpd_handle_t server)
{
    const httpd_uri_t handlers[] = {
        { .uri = "/",           .method = HTTP_GET, .handler = index_handler },
        { .uri = "/index.html", .method = HTTP_GET, .handler = index_handler },
        { .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_handler },
    };

    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &handlers[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
