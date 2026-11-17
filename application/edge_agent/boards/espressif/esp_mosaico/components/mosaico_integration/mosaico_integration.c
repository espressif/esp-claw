/* Mosaico-only assembly. Iris owns application USB; the product REPL owns UART. */
#include "board_lifecycle.h"
#include "mosaico_diagnostics.h"
#include "esp_iris.h"
#include "iris_ota_support.h"
#include "sdkconfig.h"
#include "nvs.h"
#include <string.h>

#if !CONFIG_ESP_BOARD_ESP_MOSAICO
#error "Mosaico integration must only be compiled for esp_mosaico"
#endif
#if !CONFIG_ESP_IRIS_TRANSPORT_USB || CONFIG_ESP_IRIS_TRANSPORT_UART || CONFIG_ESP_IRIS_TRANSPORT_USB_SERIAL_JTAG
#error "Mosaico Iris requires its separate application USB link"
#endif
#if CONFIG_ESP_MOSAICO_APP_AUTO_ACCEPT
#error "Mosaico application health must follow successful ESP-Claw startup"
#endif

#define MOSAICO_CLAW_MAINTENANCE_SERVICE 0x434c
#define MOSAICO_CLAW_RESET_CONFIG_METHOD 1
#define MOSAICO_CLAW_CONFIG_NAMESPACE "app"
#define MOSAICO_CLAW_RESET_CONFIRMATION "reset-esp-claw-config"
#define MOSAICO_CLAW_RESTART_DELAY_MS 500
#define MOSAICO_DIAGNOSTIC_CAPTURE_BYTES (64 * 1024)
static mosaico_diagnostics_handle_t s_diagnostics;

/* Only an explicit local maintenance request may clear application settings.
 * Keep sysmeta, all other NVS namespaces and both FATFS roots untouched. */
static esp_err_t reset_claw_config(const esp_iris_rpc_request_t *request,
                                 uint8_t *response, size_t capacity,
                                 size_t *response_size, void *ctx)
{
    (void)response;
    (void)capacity;
    (void)ctx;
    if (request->payload_size != sizeof(MOSAICO_CLAW_RESET_CONFIRMATION) - 1 ||
        memcmp(request->payload, MOSAICO_CLAW_RESET_CONFIRMATION, request->payload_size))
        return ESP_ERR_INVALID_ARG;
    nvs_handle_t settings;
    esp_err_t err = nvs_open(MOSAICO_CLAW_CONFIG_NAMESPACE, NVS_READWRITE, &settings);
    if (err != ESP_OK) return err;
    err = nvs_erase_all(settings);
    if (err == ESP_OK) err = nvs_commit(settings);
    nvs_close(settings);
    if (err != ESP_OK) return err;
    *response_size = 0;
    return esp_iris_schedule_restart(MOSAICO_CLAW_RESTART_DELAY_MS);
}

esp_err_t edge_agent_board_start(void)
{
    esp_err_t err = esp_iris_rpc_register(MOSAICO_CLAW_MAINTENANCE_SERVICE,
        MOSAICO_CLAW_RESET_CONFIG_METHOD, reset_claw_config, NULL);
    if (err != ESP_OK) return err;
    const mosaico_diagnostics_config_t diagnostics = {
        .service_id = MOSAICO_CLAW_MAINTENANCE_SERVICE,
        .stack_capture_bytes = MOSAICO_DIAGNOSTIC_CAPTURE_BYTES,
    };
    err = mosaico_diagnostics_create(&diagnostics, &s_diagnostics);
    if (err != ESP_OK) return err;
    iris_ota_support_start();
    return ESP_OK;
}

esp_err_t edge_agent_board_ready(void)
{
    return esp_iris_mark_healthy();
}
