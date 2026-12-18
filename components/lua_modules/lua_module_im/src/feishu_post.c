/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Pure rich-text conversion: no publishing or downloads before the complete bounded content is valid.
#include "feishu_internal.h"
#include <stdlib.h>
#include <string.h>
typedef struct {
    char *buf;
    size_t len, cap;
} buffer_t;
static esp_err_t append(buffer_t *b, const char *text, size_t length)
{
    if (length > CLAW_IM_TEXT_BYTES - b->len) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t needed = b->len + length + 1;
    if (needed > b->cap) {
        size_t capacity = b->cap ? b->cap * 2 : 1024;
        if (capacity < needed) {
            capacity = needed;
        }
        if (capacity > CLAW_IM_TEXT_BYTES + 1) {
            capacity = CLAW_IM_TEXT_BYTES + 1;
        }
        char *next = realloc(b->buf, capacity);
        if (!next) {
            return ESP_ERR_NO_MEM;
        }
        b->buf = next;
        b->cap = capacity;
    }
    if (length) {
        memcpy(b->buf + b->len, text, length);
    }
    b->len += length;
    b->buf[b->len] = 0;
    return ESP_OK;
}

static esp_err_t add_attachment(feishu_post_t *out, const char *kind, const char *key, const char *name)
{
    for (size_t i = 0; i < out->attachment_count; i++) {
        if (!strcmp(out->attachments[i].kind, kind) && !strcmp(out->attachments[i].key, key)) {
            return ESP_OK;
        }
    }
    if (out->attachment_count == FEISHU_MAX_ATTACHMENTS || strlen(key) >= 256 || strlen(name) >= 256) {
        return ESP_ERR_INVALID_SIZE;
    }
    out->attachments[out->attachment_count++] = (feishu_attachment_t) {
        .kind = kind, .key = key, .name = name
    };
    return ESP_OK;
}

static bool post_post_has_style(cJSON *style, const char *name)
{
    cJSON *item = NULL;

    if (!cJSON_IsArray(style) || !name) {
        return false;
    }

    cJSON_ArrayForEach(item, style) {
        if (cJSON_IsString(item) && item->valuestring && strcmp(item->valuestring, name) == 0) {
            return true;
        }
    }

    return false;
}

static cJSON *post_post_select_body(cJSON *root)
{
    static const char *locale_keys[] = {"zh_cn", "en_us", "ja_jp"};
    size_t i = 0;
    cJSON *body = NULL;
    cJSON *content = NULL;

    if (!cJSON_IsObject(root)) {
        return NULL;
    }

    content = cJSON_GetObjectItem(root, "content");
    if (cJSON_IsArray(content)) {
        return root;
    }

    for (i = 0; i < sizeof(locale_keys) / sizeof(locale_keys[0]); i++) {
        body = cJSON_GetObjectItem(root, locale_keys[i]);
        content = cJSON_IsObject(body) ? cJSON_GetObjectItem(body, "content") : NULL;
        if (cJSON_IsArray(content)) {
            return body;
        }
    }

    cJSON_ArrayForEach(body, root) {
        content = cJSON_IsObject(body) ? cJSON_GetObjectItem(body, "content") : NULL;
        if (cJSON_IsArray(content)) {
            return body;
        }
    }

    return NULL;
}

static esp_err_t post_post_append_styled_text(buffer_t *markdown, const char *text, cJSON *style)
{
    bool bold = post_post_has_style(style, "bold");
    bool italic = post_post_has_style(style, "italic");
    bool underline = post_post_has_style(style, "underline");
    bool line_through = post_post_has_style(style, "lineThrough");
    bool code_inline = post_post_has_style(style, "codeInline");
    esp_err_t err;

    if (!text) {
        return ESP_OK;
    }

    if (bold && (err = append(markdown, "**", 2)) != ESP_OK) {
        return err;
    }
    if (italic && (err = append(markdown, "*", 1)) != ESP_OK) {
        return err;
    }
    if (underline && (err = append(markdown, "<u>", 3)) != ESP_OK) {
        return err;
    }
    if (line_through && (err = append(markdown, "~~", 2)) != ESP_OK) {
        return err;
    }
    if (code_inline && (err = append(markdown, "`", 1)) != ESP_OK) {
        return err;
    }

    err = append(markdown, text, strlen(text));
    if (err != ESP_OK) {
        return err;
    }

    if (code_inline && (err = append(markdown, "`", 1)) != ESP_OK) {
        return err;
    }
    if (line_through && (err = append(markdown, "~~", 2)) != ESP_OK) {
        return err;
    }
    if (underline && (err = append(markdown, "</u>", 4)) != ESP_OK) {
        return err;
    }
    if (italic && (err = append(markdown, "*", 1)) != ESP_OK) {
        return err;
    }
    if (bold && (err = append(markdown, "**", 2)) != ESP_OK) {
        return err;
    }

    return ESP_OK;
}

static esp_err_t post_post_append_element(buffer_t *markdown, cJSON *element, feishu_post_t *out)
{
    cJSON *tag_json = NULL;
    cJSON *text_json = NULL;
    cJSON *href_json = NULL;
    cJSON *style_json = NULL;
    cJSON *language_json = NULL;
    cJSON *image_key_json = NULL;
    cJSON *file_key_json = NULL;
    cJSON *name_json = NULL;
    cJSON *user_id_json = NULL;
    const char *tag = NULL;
    const char *text = NULL;
    const char *href = NULL;
    const char *key = NULL;
    esp_err_t err;

    if (!cJSON_IsObject(element)) {
        return ESP_OK;
    }

    tag_json = cJSON_GetObjectItem(element, "tag");
    tag = cJSON_IsString(tag_json) ? tag_json->valuestring : NULL;
    if (!tag) {
        return ESP_OK;
    }

    text_json = cJSON_GetObjectItem(element, "text");
    text = cJSON_IsString(text_json) && text_json->valuestring ? text_json->valuestring : "";
    style_json = cJSON_GetObjectItem(element, "style");

    if (strcmp(tag, "text") == 0) {
        return post_post_append_styled_text(markdown, text, style_json);
    }

    if (strcmp(tag, "a") == 0) {
        href_json = cJSON_GetObjectItem(element, "href");
        href = cJSON_IsString(href_json) ? href_json->valuestring : NULL;
        if (!href || !href[0]) {
            return post_post_append_styled_text(markdown, text, style_json);
        }
        if ((err = append(markdown, "[", 1)) != ESP_OK ||
                (err = post_post_append_styled_text(markdown, text, style_json)) != ESP_OK ||
                (err = append(markdown, "](", 2)) != ESP_OK || (err = append(markdown, href, strlen(href))) != ESP_OK ||
                (err = append(markdown, ")", 1)) != ESP_OK) {
            return err;
        }
        return ESP_OK;
    }

    if (strcmp(tag, "at") == 0) {
        user_id_json = cJSON_GetObjectItem(element, "user_id");
        name_json = cJSON_GetObjectItem(element, "user_name");
        if (cJSON_IsString(user_id_json) && user_id_json->valuestring &&
                strcmp(user_id_json->valuestring, "all") == 0) {
            return append(markdown, "@all", 4);
        }
        if (cJSON_IsString(name_json) && name_json->valuestring && name_json->valuestring[0]) {
            if ((err = append(markdown, "@", 1)) != ESP_OK) {
                return err;
            }
            return append(markdown, name_json->valuestring, strlen(name_json->valuestring));
        }
        if (cJSON_IsString(user_id_json) && user_id_json->valuestring && user_id_json->valuestring[0]) {
            if ((err = append(markdown, "@", 1)) != ESP_OK) {
                return err;
            }
            return append(markdown, user_id_json->valuestring, strlen(user_id_json->valuestring));
        }
        return append(markdown, "@unknown", 8);
    }

    if (strcmp(tag, "img") == 0) {
        image_key_json = cJSON_GetObjectItem(element, "image_key");
        key = cJSON_IsString(image_key_json) ? image_key_json->valuestring : NULL;
        if (!key || !key[0]) {
            return ESP_OK;
        }
        err = add_attachment(out, "image", key, "");
        if (err != ESP_OK) {
            return err;
        }
        if ((err = append(markdown, "![image](feishu:image:", sizeof("![image](feishu:image:") - 1)) != ESP_OK ||
                (err = append(markdown, key, strlen(key))) != ESP_OK || (err = append(markdown, ")", 1)) != ESP_OK) {
            return err;
        }
        return ESP_OK;
    }

    if (strcmp(tag, "media") == 0 || strcmp(tag, "file") == 0) {
        file_key_json = cJSON_GetObjectItem(element, "file_key");
        key = cJSON_IsString(file_key_json) ? file_key_json->valuestring : NULL;
        name_json = cJSON_GetObjectItem(element, "file_name");
        text = cJSON_IsString(name_json) && name_json->valuestring && name_json->valuestring[0] ? name_json->valuestring
               : "file";
        if (!key || !key[0]) {
            return append(markdown, text, strlen(text));
        }
        err = add_attachment(out, "file", key, text);
        if (err != ESP_OK) {
            return err;
        }
        if ((err = append(markdown, "[", 1)) != ESP_OK || (err = append(markdown, text, strlen(text))) != ESP_OK ||
                (err = append(markdown, "](feishu:file:", sizeof("](feishu:file:") - 1)) != ESP_OK ||
                (err = append(markdown, key, strlen(key))) != ESP_OK || (err = append(markdown, ")", 1)) != ESP_OK) {
            return err;
        }
        return ESP_OK;
    }

    if (strcmp(tag, "code_block") == 0) {
        language_json = cJSON_GetObjectItem(element, "language");
        if ((err = append(markdown, "\n```", 4)) != ESP_OK) {
            return err;
        }
        if (cJSON_IsString(language_json) && language_json->valuestring && language_json->valuestring[0] &&
                (err = append(markdown, language_json->valuestring, strlen(language_json->valuestring))) != ESP_OK) {
            return err;
        }
        if ((err = append(markdown, "\n", 1)) != ESP_OK || (err = append(markdown, text, strlen(text))) != ESP_OK ||
                (err = append(markdown, "\n```\n", 5)) != ESP_OK) {
            return err;
        }
        return ESP_OK;
    }

    if (strcmp(tag, "hr") == 0) {
        return append(markdown, "\n---\n", 5);
    }

    return append(markdown, text, strlen(text));
}

esp_err_t feishu_post_parse(cJSON *root, feishu_post_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    cJSON *body = post_post_select_body(root);
    cJSON *content = cJSON_GetObjectItemCaseSensitive(body, "content");
    if (!cJSON_IsArray(content)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    buffer_t b = {0};
    esp_err_t err = append(&b, "", 0);
    const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "title"));
    if (err == ESP_OK && title && *title) {
        err = append(&b, "**", 2);
        if (err == ESP_OK) {
            err = append(&b, title, strlen(title));
        }
        if (err == ESP_OK) {
            err = append(&b, "**\n\n", 4);
        }
    }
    cJSON *paragraph, *element;
    cJSON_ArrayForEach(paragraph, content) {
        if (err != ESP_OK) {
            break;
        }
        if (!cJSON_IsArray(paragraph)) {
            continue;
        }
        cJSON_ArrayForEach(element, paragraph) {
            err = post_post_append_element(&b, element, out);
            if (err != ESP_OK) {
                break;
            }
        }
        if (err == ESP_OK) {
            err = append(&b, "\n", 1);
        }
    }
    if (err != ESP_OK) {
        free(b.buf);
        memset(out, 0, sizeof(*out));
        return err;
    }
    while (b.len && strchr("\r\n \t", b.buf[b.len - 1])) {
        b.buf[--b.len] = 0;
    }
    out->text = b.buf;
    return ESP_OK;
}
