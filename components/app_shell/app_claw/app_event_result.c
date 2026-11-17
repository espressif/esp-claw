// Application result side effects require the original trusted native producer.
#include "app_event_router.h"
#include "app_im_session.h"
#include "app_scheduler.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include <string.h>
static const char *TAG = "app_event_result";

void app_event_router_on_result(const claw_event_t *event, const claw_event_router_result_t *result,
                                 const claw_execution_context_t *execution, void *ctx)
{
    (void)ctx;
    if (!event || !result || !execution || execution->source != CLAW_EXECUTION_ROUTER ||
        !execution->principal || execution->event_hops || execution->session_id != event->session_id ||
        execution->request_id != event->request_id)
        return;
#if CONFIG_APP_CLAW_SCHEDULER
    if (execution->source == CLAW_EXECUTION_ROUTER && !strcmp(execution->principal, APP_ROUTER_SCHEDULER_PRINCIPAL) &&
        !strcmp(event->source, "scheduler")) {
        claw_service_ref_handle_t scheduler_ref = app_scheduler_ref_get();
        claw_scheduler_handle_t scheduler = claw_service_ref_acquire(scheduler_ref);
        if (!scheduler)
            return;
        esp_err_t outcome = result->last_error;
        if (outcome == ESP_OK && (!result->action_count || result->route == CLAW_EVENT_ROUTER_DROPPED))
            outcome = ESP_ERR_NOT_FOUND;
        esp_err_t err = claw_scheduler_complete_event(scheduler, event->event_id, outcome);
        claw_service_ref_release(scheduler_ref);
        if (err != ESP_OK)
            ESP_LOGW(TAG, "Cannot save scheduler completion: %s", esp_err_to_name(err));
        return;
    }
#endif
    if (strcmp(execution->principal, APP_ROUTER_AGENT_PRINCIPAL) || strcmp(event->source, "agent") || strcmp(event->event_type, "out_message") || !event->session_id)
        return;
    // A successful arbitrary Lua action proves processing, not an IM send.
    bool processed = result->last_error == ESP_OK && result->action_count && result->route != CLAW_EVENT_ROUTER_DROPPED;
    if (!processed && event->request_id)
        (void)claw_im_session_clear_input_request(app_im_session_get(), event->session_id, event->request_id);
    esp_err_t err =
        claw_im_catalog_set_delivery(app_im_catalog_get(), event->session_id, processed ? "processed" : "failed");
    if (err != ESP_OK)
        ESP_LOGW(TAG, "Cannot save delivery status: %s", esp_err_to_name(err));
}
