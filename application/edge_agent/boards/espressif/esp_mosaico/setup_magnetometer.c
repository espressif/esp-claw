/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdlib.h>
#include "bmm150_common.h"
#include "esp_board_manager_includes.h"
#include "esp_check.h"
#include "esp_log.h"
#include "gen_board_device_custom.h"

static const char *TAG = "MOSAICO_MAG";

static esp_err_t magnetometer_create(const char *periph_name, uint8_t i2c_addr, uint32_t frequency, void **out)
{
    ESP_RETURN_ON_FALSE(periph_name && out, ESP_ERR_INVALID_ARG, TAG, "Invalid magnetometer arguments");
    *out = NULL;
    i2c_master_bus_handle_t bus = NULL;
    ESP_RETURN_ON_ERROR(esp_board_periph_get_handle(periph_name, (void **)&bus), TAG, "I2C bus unavailable");
    struct bmm150_dev *sensor = calloc(1, sizeof(*sensor));
    ESP_RETURN_ON_FALSE(sensor, ESP_ERR_NO_MEM, TAG, "Sensor allocation failed");

    esp_err_t err = bmm150_interface_init_from_master_bus(sensor, bus, i2c_addr, frequency);
    if (err == ESP_OK && (bmm150_init(sensor) != BMM150_OK || sensor->chip_id != BMM150_CHIP_ID)) {
        err = ESP_ERR_NOT_FOUND;
    }
    if (err == ESP_OK) {
        struct bmm150_settings settings = {.pwr_mode = BMM150_POWERMODE_NORMAL, .preset_mode = BMM150_PRESETMODE_REGULAR};
        if (bmm150_set_presetmode(&settings, sensor) != BMM150_OK || bmm150_set_op_mode(&settings, sensor) != BMM150_OK) {
            err = ESP_FAIL;
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "BMM150 init failed at 0x%02X: %s", i2c_addr, esp_err_to_name(err));
        if (sensor->intf_ptr) {
            esp_err_t cleanup = bmm150_interface_deinit_device(sensor);
            if (cleanup != ESP_OK) {
                /* Keep the context alive: the I2C device is still registered. */
                ESP_LOGE(TAG, "Sensor cleanup failed: %s", esp_err_to_name(cleanup));
                return cleanup;
            }
        }
        free(sensor);
        return err;
    }
    *out = sensor;
    return ESP_OK;
}

static int magnetometer_deinit(void *handle)
{
    struct bmm150_dev *sensor = handle;
    ESP_RETURN_ON_FALSE(sensor, ESP_ERR_INVALID_ARG, TAG, "Invalid magnetometer handle");
    struct bmm150_settings settings = {.pwr_mode = BMM150_POWERMODE_SUSPEND};
    if (bmm150_set_op_mode(&settings, sensor) != BMM150_OK) {
        ESP_LOGW(TAG, "BMM150 suspend failed");
    }
    esp_err_t err = bmm150_interface_deinit_device(sensor);
    if (err == ESP_OK) {
        free(sensor);
    }
    return err;
}

static int magnetometer_sensor_init(void *config, int size, void **out)
{
    ESP_RETURN_ON_FALSE(config && size == sizeof(dev_custom_magnetometer_sensor_config_t), ESP_ERR_INVALID_ARG, TAG, "Invalid magnetometer config");
    const dev_custom_magnetometer_sensor_config_t *cfg = config;
    return magnetometer_create(cfg->peripheral_name, cfg->i2c_addr, cfg->frequency, out);
}

static int magnetometer_sensor_2_init(void *config, int size, void **out)
{
    ESP_RETURN_ON_FALSE(config && size == sizeof(dev_custom_magnetometer_sensor_2_config_t), ESP_ERR_INVALID_ARG, TAG, "Invalid magnetometer config");
    const dev_custom_magnetometer_sensor_2_config_t *cfg = config;
    return magnetometer_create(cfg->peripheral_name, cfg->i2c_addr, cfg->frequency, out);
}

CUSTOM_DEVICE_IMPLEMENT(magnetometer_sensor, magnetometer_sensor_init, magnetometer_deinit);
CUSTOM_DEVICE_IMPLEMENT(magnetometer_sensor_2, magnetometer_sensor_2_init, magnetometer_deinit);
