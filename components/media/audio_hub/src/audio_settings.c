/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "audio_settings.h"
#include "audio_hub.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define SETTINGS_CONFIG_TYPE audio_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "audio_settings.def"
};
#undef SETTINGS_FIELD
#undef SETTINGS_CONFIG_TYPE

const settings_schema_t audio_settings_schema = SETTINGS_SCHEMA("audio", "cfg_audio", audio_settings_t, fields, NULL);

static bool parse_uint_value(const char *text, unsigned long *out)
{
    if (!text || !text[0]) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long value = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') {
        return false;
    }
    *out = value;
    return true;
}

esp_err_t audio_hub_apply_settings(const audio_settings_t *settings)
{
    if (!settings) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!audio_hub_is_started()) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    unsigned long volume = 0;
    unsigned long gain = 0;
    if (!parse_uint_value(settings->audio_output_volume, &volume) || volume > 100 ||
            !parse_uint_value(settings->audio_input_gain, &gain) || gain > AUDIO_CAPTURE_INPUT_GAIN_DB_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

#if CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT
    audio_mixer_handle_t mixer = NULL;
    esp_err_t err = audio_hub_get_mixer(&mixer);
    if (err == ESP_OK) {
        err = audio_mixer_set_output_volume(mixer, (int)volume);
    }
    audio_capture_handle_t capture = NULL;
    if (err == ESP_OK) {
        err = audio_hub_get_capture(&capture);
        if (err == ESP_OK) {
            err = audio_capture_set_input_gain(capture, (float)gain);
        }
    }
    return err;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
