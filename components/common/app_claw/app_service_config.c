#include "app_service_config.h"
#include <ctype.h>
#include <string.h>

static const char *const channels[] = {"telegram", "qq", "feishu", "wechat"};
static bool token(const char *start, const char *end, const char *value)
{
    while (start < end && isspace((unsigned char)*start))
        ++start;
    while (end > start && isspace((unsigned char)end[-1]))
        --end;
    return (size_t)(end - start) == strlen(value) && !memcmp(start, value, end - start);
}
bool app_channel_enabled(const char *selection, const char *channel)
{
    if (!selection || !channel)
        return false;
    const char *end = selection + strlen(selection);
    if (token(selection, end, ""))
        return true;
    const char *p = selection;
    while (p < end) {
        const char *comma = strchr(p, ',');
        if (!comma)
            comma = end;
        if (token(p, comma, channel))
            return true;
        p = comma == end ? end : comma + 1;
    }
    return false;
}
esp_err_t app_service_config_validate(const app_claw_config_t *config)
{
    if (!config)
        return ESP_ERR_INVALID_ARG;
    const char *const flags[] = {config->scheduler_enabled, config->time_sync_enabled, config->mcp_server_enabled};
    for (size_t i = 0; i < sizeof(flags) / sizeof(flags[0]); ++i) {
        if (strnlen(flags[i], 8) >= 8 || (strcmp(flags[i], "true") && strcmp(flags[i], "false")))
            return ESP_ERR_INVALID_ARG;
    }
    const char *p = config->enabled_channels;
    size_t length = strnlen(p, sizeof(config->enabled_channels));
    if (length >= sizeof(config->enabled_channels))
        return ESP_ERR_INVALID_ARG;
    const char *end = p + length;
    if (token(p, end, "") || token(p, end, "none") || token(p, end, "__none__"))
        return ESP_OK;
    unsigned seen = 0;
    while (p < end) {
        const char *comma = strchr(p, ',');
        if (!comma)
            comma = end;
        unsigned bit = 0;
        for (size_t i = 0; i < sizeof(channels) / sizeof(channels[0]); ++i)
            if (token(p, comma, channels[i]))
                bit = 1U << i;
        if (!bit || (seen & bit) || comma + 1 == end)
            return ESP_ERR_INVALID_ARG;
        seen |= bit;
        p = comma == end ? end : comma + 1;
    }
    return ESP_OK;
}
