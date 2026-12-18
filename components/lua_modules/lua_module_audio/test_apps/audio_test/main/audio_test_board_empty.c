/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include "esp_board_manager.h"
#include "esp_board_device.h"
#include "esp_board_periph.h"

/* Software and mock-codec fixtures have no generated board devices. */
const esp_board_info_t g_esp_board_info = {.name = "audio_test"};
ESP_BOARD_TABLE_CONST esp_board_periph_desc_t g_esp_board_peripherals[] = {{0}};
ESP_BOARD_TABLE_CONST esp_board_device_desc_t g_esp_board_devices[] = {{0}};
esp_board_periph_entry_t g_esp_board_periph_handles[] = {{0}};
esp_board_device_handle_t g_esp_board_device_handles[] = {{0}};
