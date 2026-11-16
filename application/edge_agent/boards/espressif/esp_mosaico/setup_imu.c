/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "bmi270_api.h"
#include "esp_board_manager_includes.h"
#include "esp_check.h"
#include "esp_log.h"
#include "gen_board_device_custom.h"

static const char *TAG = "MOSAICO_IMU";

static esp_err_t imu_sensor_configure(bmi270_handle_t sensor)
{
    struct bmi2_sens_config settings[2] = {{.type = BMI2_ACCEL}, {.type = BMI2_GYRO}};
    const uint8_t sensors[] = {BMI2_ACCEL, BMI2_GYRO};

    ESP_RETURN_ON_FALSE(bmi2_set_adv_power_save(BMI2_DISABLE, sensor) == BMI2_OK, ESP_FAIL, TAG, "Disable advanced power save failed");
    ESP_RETURN_ON_FALSE(bmi2_get_sensor_config(settings, 2, sensor) == BMI2_OK, ESP_FAIL, TAG, "Get sensor config failed");
    settings[0].cfg.acc.odr = BMI2_ACC_ODR_100HZ;
    settings[0].cfg.acc.range = BMI2_ACC_RANGE_2G;
    settings[0].cfg.acc.bwp = BMI2_ACC_NORMAL_AVG4;
    settings[0].cfg.acc.filter_perf = BMI2_PERF_OPT_MODE;
    settings[1].cfg.gyr.odr = BMI2_GYR_ODR_100HZ;
    settings[1].cfg.gyr.range = BMI2_GYR_RANGE_500;
    settings[1].cfg.gyr.bwp = BMI2_GYR_NORMAL_MODE;
    settings[1].cfg.gyr.noise_perf = BMI2_PERF_OPT_MODE;
    settings[1].cfg.gyr.filter_perf = BMI2_PERF_OPT_MODE;
    ESP_RETURN_ON_FALSE(bmi2_set_sensor_config(settings, 2, sensor) == BMI2_OK, ESP_FAIL, TAG, "Set sensor config failed");
    ESP_RETURN_ON_FALSE(bmi270_sensor_enable(sensors, 2, sensor) == BMI2_OK, ESP_FAIL, TAG, "Enable accel/gyro failed");
    return ESP_OK;
}

static int imu_sensor_init(void *config, int size, void **out)
{
    ESP_RETURN_ON_FALSE(config && out && size == sizeof(dev_custom_imu_sensor_config_t), ESP_ERR_INVALID_ARG, TAG, "Invalid IMU config");
    *out = NULL;
    const dev_custom_imu_sensor_config_t *cfg = config;
    i2c_master_bus_handle_t bus = NULL;
    ESP_RETURN_ON_ERROR(esp_board_periph_get_handle(cfg->peripheral_name, (void **)&bus), TAG, "I2C bus unavailable");

    /* The sensor borrows the board bus; deleting it leaves the bus alive. */
    bmi270_handle_t sensor = NULL;
    esp_err_t err = bmi270_sensor_create_from_master_bus_with_address(bus, cfg->i2c_addr, &sensor,
                                                                       bmi270_config_file, BMI2_GYRO_CROSS_SENS_ENABLE | BMI2_CRT_RTOSK_ENABLE);
    if (err == ESP_OK) {
        err = imu_sensor_configure(sensor);
    }
    if (err != ESP_OK) {
        if (sensor) {
            (void)bmi270_sensor_del(&sensor);
        }
        ESP_LOGE(TAG, "IMU init failed: %s", esp_err_to_name(err));
        return err;
    }
    *out = sensor;
    return ESP_OK;
}

static int imu_sensor_deinit(void *handle)
{
    bmi270_handle_t sensor = handle;
    return bmi270_sensor_del(&sensor);
}

CUSTOM_DEVICE_IMPLEMENT(imu_sensor, imu_sensor_init, imu_sensor_deinit);
