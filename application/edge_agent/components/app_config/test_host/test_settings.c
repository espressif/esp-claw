#include "app_config.h"
#include "app_service_config.h"
#include "settings_store.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *key, *value;
    bool wrong_type;
} entry_t;
static entry_t entries[128];
static const char *fail_key;
static const char *last_written;
static unsigned mutations;
static entry_t *get(const char *key, bool create)
{
    for (size_t i = 0; i < 128; i++)
        if (entries[i].key && !strcmp(entries[i].key, key))
            return &entries[i];
    if (create)
        for (size_t i = 0; i < 128; i++)
            if (!entries[i].key) {
                entries[i].key = strdup(key);
                assert(entries[i].key);
                return &entries[i];
            }
    return NULL;
}
static void reset(void)
{
    for (size_t i = 0; i < 128; i++) {
        free(entries[i].key);
        free(entries[i].value);
    }
    memset(entries, 0, sizeof(entries));
    fail_key = last_written = NULL;
    mutations = 0;
}
esp_err_t settings_store_init(const settings_store_config_t *config)
{
    assert(!strcmp(config->namespace_name, "app"));
    return ESP_OK;
}
esp_err_t settings_store_has_key(const char *key, bool *out)
{
    *out = get(key, false) != NULL;
    return ESP_OK;
}
esp_err_t settings_store_get_string(const char *key, char *buf, size_t size, const char *fallback)
{
    entry_t *e = get(key, false);
    if (e && e->wrong_type)
        return ESP_ERR_NVS_TYPE_MISMATCH;
    const char *text = e ? e->value : fallback;
    if (strlen(text) >= size)
        return ESP_ERR_NVS_INVALID_LENGTH;
    strcpy(buf, text);
    return ESP_OK;
}
esp_err_t settings_store_set_string(const char *key, const char *text)
{
    if (fail_key && !strcmp(fail_key, key))
        return ESP_FAIL;
    entry_t *e = get(key, true);
    assert(e);
    char *copy = strdup(text);
    assert(copy);
    free(e->value);
    e->value = copy;
    e->wrong_type = false;
    last_written = key;
    ++mutations;
    return ESP_OK;
}
esp_err_t settings_store_erase_key(const char *key)
{
    entry_t *e = get(key, false);
    if (e) {
        free(e->key);
        free(e->value);
        memset(e, 0, sizeof(*e));
        ++mutations;
    }
    return ESP_OK;
}
esp_err_t settings_store_erase_all(void)
{
    assert(!"Configuration initialization must never erase stored settings");
    return ESP_FAIL;
}
esp_err_t settings_store_commit(void)
{
    return ESP_OK;
}
const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "host";
}
static void put(const char *key, const char *text)
{
    assert(settings_store_set_string(key, text) == ESP_OK);
}
static void expect(const char *key, const char *text)
{
    entry_t *e = get(key, false);
    assert(e && !strcmp(e->value, text));
}
int main(void)
{
    app_config_t *config = calloc(1, sizeof(*config));
    assert(config);
    app_claw_config_t *native = calloc(1, sizeof(*native));
    assert(native);
    assert(app_config_init() == ESP_OK);
    expect("cfg_ver", "2");
    assert(app_config_load(config) == ESP_OK);
    assert(!strcmp(config->runtime_format, "2"));
    app_config_to_claw(config, native);
    assert(app_service_config_validate(native) == ESP_OK);
    reset();
    put("cfg_ver", "1");
    put("llm_api_key", "keep-secret");
    put("wifi_ssid", "keep-wifi");
    put("en_cap_groups", "__none__");
    put("custom_setting", "retain");
    unsigned before = mutations;
    assert(app_config_init() == ESP_OK && mutations == before);
    assert(app_config_load(config) == ESP_OK);
    assert(!strcmp(config->runtime_format, "1"));
    expect("en_cap_groups", "__none__");
    expect("llm_api_key", "keep-secret");
    expect("custom_setting", "retain");
    // Interrupted writes must not advance the format marker or delete legacy selection.
    strcpy(config->runtime_format, "2");
    strcpy(config->enabled_channels, "none");
    strcpy(config->scheduler_enabled, "false");
    fail_key = "en_channels";
    assert(app_config_save(config) == ESP_FAIL);
    expect("cfg_ver", "1");
    expect("en_cap_groups", "__none__");
    fail_key = NULL;
    assert(app_config_save(config) == ESP_OK);
    expect("cfg_ver", "2");
    expect("en_channels", "none");
    assert(!strcmp(last_written, "cfg_ver"));
    assert(!get("en_cap_groups", false));
    expect("custom_setting", "retain");
    expect("llm_api_key", "keep-secret");
    before = mutations;
    strcpy(config->time_sync_enabled, "maybe");
    assert(app_config_save(config) == ESP_ERR_INVALID_ARG && mutations == before);
    strcpy(config->time_sync_enabled, "true");
    strcpy(config->enabled_channels, "telegram,unknown");
    assert(app_config_save(config) == ESP_ERR_INVALID_ARG && mutations == before);
    strcpy(config->enabled_channels, "telegram,telegram");
    assert(app_config_save(config) == ESP_ERR_INVALID_ARG);
    strcpy(config->enabled_channels, " telegram , qq ");
    assert(app_config_save(config) == ESP_OK);
    assert(app_channel_enabled(config->enabled_channels, "telegram") &&
           !app_channel_enabled(config->enabled_channels, "wechat"));
    assert(app_channel_enabled("  ", "qq") && !app_channel_enabled("__none__", "qq"));
    reset();
    put("cfg_ver", "9999999999999999");
    put("wifi_ssid", "never-reset");
    before = mutations;
    assert(app_config_init() == ESP_OK && mutations == before);
    assert(app_config_load(config) == ESP_OK);
    assert(!strcmp(config->runtime_format, "invalid"));
    expect("wifi_ssid", "never-reset");
    get("cfg_ver", false)->wrong_type = true;
    assert(app_config_init() == ESP_OK && mutations == before);
    assert(app_config_load(config) == ESP_OK);
    assert(!strcmp(config->runtime_format, "invalid"));
    reset();
    put("en_cap_groups", "unknown_external_group");
    before = mutations;
    assert(app_config_init() == ESP_OK && mutations == before);
    assert(!get("cfg_ver", false));
    put("en_lua_mods", "storage,thread");
    before = mutations;
    app_config_migration_t *exported = calloc(1, sizeof(*exported));
    assert(exported);
    assert(app_config_load_migration(exported) == ESP_OK && mutations == before);
    assert(!strcmp(exported->enabled_lua_modules, "storage,thread"));
    assert(exported->enabled_cap_groups_present && !strcmp(exported->enabled_cap_groups, "unknown_external_group"));
    reset();
    assert(app_config_load_migration(exported) == ESP_OK);
    assert(!exported->enabled_cap_groups_present && !exported->enabled_cap_groups[0]);
    put("en_cap_groups", "");
    assert(app_config_load_migration(exported) == ESP_OK && exported->enabled_cap_groups_present);
    get("en_cap_groups", false)->wrong_type = true;
    assert(app_config_load_migration(exported) == ESP_ERR_NVS_TYPE_MISMATCH);
    free(exported);
    reset();
    free(config);
    free(native);
    puts("PASS: preserved legacy/corrupt settings, explicit format commit, partial failure and channel/service "
         "validation");
}
