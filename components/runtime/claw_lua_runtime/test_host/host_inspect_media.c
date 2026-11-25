/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Media codec is not exercised here; production provider, transport and Lua binding are.
#include "llm_inspect_internal.h"
#include <stdlib.h>
#include <string.h>
esp_err_t llm_inspect_media_load(const char *path, size_t limit, llm_inspect_media_t *media, char **error)
{
    (void)path; (void)limit; (void)error;
    media->base64_data = strdup("AA=="); strcpy(media->mime_type, "image/png"); media->original_size = 1;
    return media->base64_data ? ESP_OK : ESP_ERR_NO_MEM;
}

void llm_inspect_media_free(llm_inspect_media_t *media)
{
    free(media->base64_data);
    memset(media, 0, sizeof(*media));
}
