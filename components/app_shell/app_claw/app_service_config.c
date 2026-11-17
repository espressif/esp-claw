#include "app_service_config.h"
esp_err_t app_service_config_validate(const app_claw_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
#define VALIDATE(schema, member) do { esp_err_t err = settings_schema_validate(&schema, &config->member, NULL); if (err != ESP_OK) return err; } while (0)
    VALIDATE(app_llm_settings_schema, llm);
    VALIDATE(telegram_settings_schema, telegram);
    VALIDATE(qq_settings_schema, qq);
    VALIDATE(feishu_settings_schema, feishu);
    VALIDATE(wechat_settings_schema, wechat);
    VALIDATE(web_search_settings_schema, search);
    VALIDATE(http_settings_schema, http);
    VALIDATE(scheduler_settings_schema, scheduler);
    VALIDATE(time_sync_settings_schema, time_sync);
    VALIDATE(mcp_server_settings_schema, mcp_server);
#undef VALIDATE
    return ESP_OK;
}
