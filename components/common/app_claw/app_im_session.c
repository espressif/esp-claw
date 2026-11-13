// Application ownership of IM cursors and catalog; services never look them up globally.
#include "app_im_session.h"
#include "claw_event_publisher.h"
static claw_im_session_handle_t s_session;
static claw_im_catalog_handle_t s_catalog;
static esp_err_t publish(const claw_event_t *event, void *ctx)
{
    (void)ctx;
    return claw_event_router_try_publish(event);
}
claw_im_session_handle_t app_im_session_get(void)
{
    return s_session;
}
claw_im_catalog_handle_t app_im_catalog_get(void)
{
    return s_catalog;
}
esp_err_t app_im_session_create(claw_agent_service_handle_t agent, const char *catalog_path)
{
    if (s_session || s_catalog)
        return ESP_ERR_INVALID_STATE;
    const claw_im_catalog_config_t catalog = {.path = catalog_path, .agent = agent};
    esp_err_t err = claw_im_catalog_create(&catalog, &s_catalog);
    if (err != ESP_OK)
        return err;
    const claw_im_session_config_t config = {
        .agent = agent, .catalog = s_catalog, .bindings_namespace = "claw_im", .publish = publish};
    err = claw_im_session_create(&config, &s_session);
    if (err != ESP_OK) {
        claw_im_catalog_delete(s_catalog);
        s_catalog = NULL;
    }
    return err;
}
esp_err_t app_im_session_delete(void)
{
    esp_err_t err = claw_im_session_delete(s_session);
    if (err != ESP_OK)
        return err;
    s_session = NULL;
    err = claw_im_catalog_delete(s_catalog);
    if (err == ESP_OK)
        s_catalog = NULL;
    return err;
}
