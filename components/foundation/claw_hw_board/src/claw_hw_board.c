/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_hw_board.h"
#include "claw_hw_board_priv.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_board_device.h"
#include "esp_board_manager.h"
#include "esp_board_periph.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/spi_types.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#if CONFIG_ESP_CONSOLE_UART && !CONFIG_IDF_TARGET_LINUX
#include "soc/uart_pins.h"
#endif
#if SOC_SDMMC_HOST_SUPPORTED && !SOC_SDMMC_USE_GPIO_MATRIX
#if __has_include("hal/sdmmc_periph.h")
#include "hal/sdmmc_periph.h"
#else
#include "soc/sdmmc_periph.h"
#endif
#endif
#if SOC_ADC_SUPPORTED
#if __has_include("hal/adc_periph.h")
#include "hal/adc_periph.h"
#else
#include "soc/adc_periph.h"
#endif
#endif
/* IDF 6 moves peripheral counts from SoC capabilities to HAL. */
#if SOC_I2S_SUPPORTED
#ifdef SOC_I2S_NUM
#define BRIDGE_I2S_COUNT SOC_I2S_NUM
#else
#include "hal/i2s_ll.h"
#define BRIDGE_I2S_COUNT I2S_LL_GET(INST_NUM)
#endif
#endif
#if SOC_ADC_SUPPORTED
#ifdef SOC_ADC_CHANNEL_NUM
#define BRIDGE_ADC_CHANNEL_COUNT(unit) SOC_ADC_CHANNEL_NUM(unit)
#else
#define BRIDGE_ADC_CHANNEL_COUNT(unit) ADC_LL_CHANNEL_NUM(unit)
#endif
#endif

static const char *TAG = "claw_hw_board";

/* SDMMC: slot, clock, command and up to eight data pins. */
#define RESOURCE_MAX_KEYS 11

typedef struct {
    char (*keys)[CLAW_HW_KEY_SIZE];
    claw_hw_resource_config_t *resources;
    const char **names;
    size_t count;
    size_t capacity;
} bridge_catalog_t;

/* Temporary batch storage; this does not limit the registry. */
static size_t physical_catalog_size(void)
{
    const claw_hw_board_config_t *board = &claw_hw_board_generated;
    size_t capacity = GPIO_NUM_MAX + SOC_SPI_PERIPH_NUM + board->group_count;
#if SOC_I2C_SUPPORTED
    capacity += SOC_I2C_NUM;
#endif
#if SOC_UART_SUPPORTED
    capacity += SOC_UART_NUM;
#endif
#if SOC_I2S_SUPPORTED
    capacity += BRIDGE_I2S_COUNT;
#endif
#if SOC_ADC_SUPPORTED
    for (int unit = 0; unit < SOC_ADC_PERIPH_NUM; ++unit) {
        capacity += BRIDGE_ADC_CHANNEL_COUNT(unit) + 1;
    }
#endif
#if SOC_LEDC_SUPPORTED
    capacity += LEDC_SPEED_MODE_MAX * (LEDC_TIMER_MAX + LEDC_CHANNEL_MAX);
#endif
#if SOC_TOUCH_SENSOR_SUPPORTED
    capacity += 1;
#endif
    for (size_t i = 0; i < board->group_count; ++i) {
        capacity += board->groups[i].resource_count * RESOURCE_MAX_KEYS;
    }
    return capacity;
}

static void catalog_delete(bridge_catalog_t *catalog)
{
    if (!catalog) {
        return;
    }
    free(catalog->names);
    free(catalog->resources);
    free(catalog->keys);
    free(catalog);
}

static bridge_catalog_t *catalog_create(size_t capacity)
{
    bridge_catalog_t *catalog = calloc(1, sizeof(*catalog));
    if (!catalog) {
        return NULL;
    }
    catalog->capacity = capacity ? capacity : 1;
    catalog->keys = calloc(catalog->capacity, sizeof(*catalog->keys));
    catalog->resources = calloc(catalog->capacity, sizeof(*catalog->resources));
    catalog->names = calloc(catalog->capacity, sizeof(*catalog->names));
    if (!catalog->keys || !catalog->resources || !catalog->names) {
        catalog_delete(catalog);
        return NULL;
    }
    return catalog;
}

static esp_err_t catalog_add(bridge_catalog_t *catalog, const char *key, claw_hw_policy_t policy)
{
    if (!key || !key[0] || strlen(key) >= CLAW_HW_KEY_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t index = 0;
    while (index < catalog->count && strcmp(catalog->keys[index], key) != 0) {
        ++index;
    }
    if (index == catalog->count) {
        if (index == catalog->capacity) {
            return ESP_ERR_INVALID_SIZE;
        }
        strcpy(catalog->keys[index], key);
        catalog->resources[index] = (claw_hw_resource_config_t) {
            catalog->keys[index], policy
        };
        catalog->names[index] = catalog->keys[index];
        ++catalog->count;
    } else if (catalog->resources[index].policy != policy) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t catalog_add_resource(bridge_catalog_t *catalog, claw_hw_board_resource_kind_t kind, int a, int b)
{
    char key[CLAW_HW_KEY_SIZE];
    const char *result = NULL;
    switch (kind) {
    case CLAW_HW_BOARD_GPIO:
        if (a < 0 || a >= GPIO_NUM_MAX || !GPIO_IS_VALID_GPIO(a)) {
            return ESP_ERR_INVALID_ARG;
        }
        result = claw_hw_key_gpio(key, sizeof(key), a); break;
    case CLAW_HW_BOARD_I2C_BUS: result = claw_hw_key_i2c_controller(key, sizeof(key), a); break;
    case CLAW_HW_BOARD_I2C_ADDR: result = claw_hw_key_i2c_addr(key, sizeof(key), a, b); break;
    case CLAW_HW_BOARD_I2S_BUS: result = claw_hw_key_i2s_bus(key, sizeof(key), a); break;
    case CLAW_HW_BOARD_SPI_BUS: result = claw_hw_key_spi_bus(key, sizeof(key), a); break;
    case CLAW_HW_BOARD_UART_BUS: result = claw_hw_key_uart_bus(key, sizeof(key), a); break;
    case CLAW_HW_BOARD_ADC_UNIT: result = claw_hw_key_adc_unit(key, sizeof(key), a); break;
    case CLAW_HW_BOARD_ADC_CHANNEL: result = claw_hw_key_adc_channel(key, sizeof(key), a, b); break;
    case CLAW_HW_BOARD_LEDC_TIMER: result = claw_hw_key_ledc_timer(key, sizeof(key), a, b); break;
    case CLAW_HW_BOARD_LEDC_CHANNEL: result = claw_hw_key_ledc_channel(key, sizeof(key), a, b); break;
    case CLAW_HW_BOARD_SDMMC_SLOT: result = claw_hw_key_sdmmc_slot(key, sizeof(key), a); break;
    case CLAW_HW_BOARD_DSI_BUS: result = claw_hw_key_dsi_bus(key, sizeof(key), a); break;
    case CLAW_HW_BOARD_LDO_CHANNEL: result = claw_hw_key_ldo_channel(key, sizeof(key), a); break;
    default: return ESP_ERR_INVALID_ARG;
    }
    return catalog_add(catalog, result, CLAW_HW_EXCLUSIVE);
}

static esp_err_t catalog_add_device(bridge_catalog_t *catalog, const claw_hw_board_group_t *group)
{
    if (!group->device) {
        return ESP_OK;
    }
    char key[CLAW_HW_KEY_SIZE];
    return catalog_add(catalog, claw_hw_key_device(key, sizeof(key), group->name), CLAW_HW_EXCLUSIVE);
}

#define ADD(kind, a, b) do { \
    esp_err_t err = catalog_add_resource(catalog, CLAW_HW_BOARD_##kind, a, b); \
    if (err != ESP_OK) return err; \
} while (0)

static esp_err_t add_board_resource(bridge_catalog_t *catalog, const claw_hw_board_resource_t *resource)
{
    esp_err_t err = catalog_add_resource(catalog, resource->kind, resource->a, resource->b);
    if (err != ESP_OK) {
        return err;
    }
#if SOC_ADC_SUPPORTED
    if (resource->kind == CLAW_HW_BOARD_ADC_CHANNEL) {
        int unit = resource->a, channel = resource->b;
        if (unit < 0 || unit >= SOC_ADC_PERIPH_NUM || channel < 0 || channel >= BRIDGE_ADC_CHANNEL_COUNT(unit)) {
            return ESP_ERR_INVALID_ARG;
        }
        ADD(GPIO, adc_channel_io_map[unit][channel], 0);
    }
#endif
#if SOC_SDMMC_HOST_SUPPORTED && !SOC_SDMMC_USE_GPIO_MATRIX
    if (resource->kind == CLAW_HW_BOARD_SDMMC_SLOT) {
        int slot = resource->a, width = resource->b;
        if (slot < 0 || slot >= SOC_SDMMC_NUM_SLOTS || (width != 1 && width != 4 && width != 8)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (width > sdmmc_slot_info[slot].width) {
            return ESP_ERR_INVALID_ARG;
        }
        const sdmmc_slot_io_info_t *pins = &sdmmc_slot_gpio_num[slot];
        const int data[] = {pins->d0, pins->d1, pins->d2, pins->d3, pins->d4, pins->d5, pins->d6, pins->d7};
        ADD(GPIO, pins->clk, 0);
        ADD(GPIO, pins->cmd, 0);
        for (int i = 0; i < width; ++i) {
            ADD(GPIO, data[i], 0);
        }
    }
#endif
    return ESP_OK;
}

static esp_err_t build_catalog(bridge_catalog_t *catalog)
{
    for (int pin = 0; pin < GPIO_NUM_MAX; ++pin) {
        if (GPIO_IS_VALID_GPIO(pin)) {
            ADD(GPIO, pin, 0);
        }
    }
    for (int host = SPI2_HOST; host < SOC_SPI_PERIPH_NUM; ++host) {
        ADD(SPI_BUS, host, 0);
    }
#if SOC_I2C_SUPPORTED
    for (int port = 0; port < SOC_I2C_NUM; ++port) {
        ADD(I2C_BUS, port, 0);
    }
#endif
#if SOC_UART_SUPPORTED
    for (int port = 0; port < SOC_UART_NUM; ++port) {
        ADD(UART_BUS, port, 0);
    }
#endif
#if SOC_I2S_SUPPORTED
    for (int port = 0; port < BRIDGE_I2S_COUNT; ++port) {
        ADD(I2S_BUS, port, 0);
    }
#endif
#if SOC_ADC_SUPPORTED
    for (int unit = 0; unit < SOC_ADC_PERIPH_NUM; ++unit) {
        ADD(ADC_UNIT, unit, 0);
        for (int channel = 0; channel < BRIDGE_ADC_CHANNEL_COUNT(unit); ++channel) {
            ADD(ADC_CHANNEL, unit, channel);
        }
    }
#endif
#if SOC_LEDC_SUPPORTED
    for (int mode = 0; mode < LEDC_SPEED_MODE_MAX; ++mode) {
        for (int timer = 0; timer < LEDC_TIMER_MAX; ++timer) {
            ADD(LEDC_TIMER, mode, timer);
        }
        for (int channel = 0; channel < LEDC_CHANNEL_MAX; ++channel) {
            ADD(LEDC_CHANNEL, mode, channel);
        }
    }
#endif
#if SOC_TOUCH_SENSOR_SUPPORTED
    {
        char key[CLAW_HW_KEY_SIZE];
        const char *touch_key = claw_hw_key_touch_ctrl(key, sizeof(key));
        esp_err_t touch_err = catalog_add(catalog, touch_key, CLAW_HW_EXCLUSIVE);
        if (touch_err != ESP_OK) {
            return touch_err;
        }
    }
#endif
    const claw_hw_board_config_t *board = &claw_hw_board_generated;
    for (size_t i = 0; i < board->group_count; ++i) {
        const claw_hw_board_group_t *group = &board->groups[i];
        for (size_t j = 0; j < group->resource_count; ++j) {
            /* I2C addresses are checked when the device claims them. */
            if (group->resources[j].kind == CLAW_HW_BOARD_I2C_ADDR) {
                continue;
            }
            esp_err_t err = add_board_resource(catalog, &group->resources[j]);
            if (err != ESP_OK) {
                return err;
            }
        }
        esp_err_t err = catalog_add_device(catalog, group);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}
#undef ADD

/* Generated by Board Manager; tables are read after board pre-init has applied its edits. */
extern ESP_BOARD_TABLE_CONST esp_board_periph_desc_t g_esp_board_peripherals[];
extern esp_board_periph_entry_t g_esp_board_periph_handles[];
extern esp_board_device_handle_t g_esp_board_device_handles[];

typedef struct {
    claw_hw_board_init_func_t init;     /* Board Manager driver ops wrapped by this entry's hooks */
    claw_hw_board_deinit_func_t deinit;
    claw_hw_claim_id_t claim;           /* Claim and users are kept on the first entry of an alias group */
    size_t users;
} board_entry_t;

typedef struct {
    claw_hw_registry_handle_t registry;
    board_entry_t entries[];            /* Indexed like claw_hw_board_generated.groups */
} board_bridge_t;

/* One board manager per firmware; its bridge lives until reboot. */
static board_bridge_t *s_bridge;
#if CONFIG_ESP_CONSOLE_UART && !CONFIG_IDF_TARGET_LINUX && SOC_UART_SUPPORTED
static claw_hw_claim_id_t s_console_claim;
#endif
static SemaphoreHandle_t s_board_lock;
static StaticSemaphore_t s_board_lock_buf;
static atomic_int s_board_lock_state = 0;

static SemaphoreHandle_t board_get_lock(void)
{
    int state = atomic_load(&s_board_lock_state);
    if (state == 2) {
        return s_board_lock;
    }
    int expected = 0;
    if (atomic_compare_exchange_strong(&s_board_lock_state, &expected, 1)) {
        s_board_lock = xSemaphoreCreateRecursiveMutexStatic(&s_board_lock_buf);
        atomic_store(&s_board_lock_state, 2);
    } else {
        while (atomic_load(&s_board_lock_state) != 2) {
            taskYIELD();
        }
    }
    return s_board_lock;
}

static void claim_console_uart(claw_hw_registry_handle_t registry)
{
#if CONFIG_ESP_CONSOLE_UART && !CONFIG_IDF_TARGET_LINUX && SOC_UART_SUPPORTED
    if (CONFIG_ESP_CONSOLE_UART_NUM < 0 || CONFIG_ESP_CONSOLE_UART_NUM >= SOC_UART_NUM || s_console_claim) {
        return;
    }
    char bus_key[CLAW_HW_KEY_SIZE], tx_key[CLAW_HW_KEY_SIZE], rx_key[CLAW_HW_KEY_SIZE];
    const char *keys[3];
    size_t count = 0;
    const char *bus = claw_hw_key_uart_bus(bus_key, sizeof(bus_key), CONFIG_ESP_CONSOLE_UART_NUM);
    if (!bus) {
        return;
    }
    keys[count++] = bus;

    int tx_gpio = -1;
    int rx_gpio = -1;
#if CONFIG_ESP_CONSOLE_UART_CUSTOM
    if (CONFIG_ESP_CONSOLE_UART_NUM == 0) {
        tx_gpio = (CONFIG_ESP_CONSOLE_UART_TX_GPIO >= 0) ? CONFIG_ESP_CONSOLE_UART_TX_GPIO : U0TXD_GPIO_NUM;
        rx_gpio = (CONFIG_ESP_CONSOLE_UART_RX_GPIO >= 0) ? CONFIG_ESP_CONSOLE_UART_RX_GPIO : U0RXD_GPIO_NUM;
    } else {
        tx_gpio = CONFIG_ESP_CONSOLE_UART_TX_GPIO;
        rx_gpio = CONFIG_ESP_CONSOLE_UART_RX_GPIO;
    }
#elif CONFIG_ESP_CONSOLE_UART_DEFAULT
    if (CONFIG_ESP_CONSOLE_UART_NUM == 0) {
        tx_gpio = U0TXD_GPIO_NUM;
        rx_gpio = U0RXD_GPIO_NUM;
    }
#endif
    if (tx_gpio >= 0 && tx_gpio < GPIO_NUM_MAX && GPIO_IS_VALID_GPIO(tx_gpio)) {
        const char *k = claw_hw_key_gpio(tx_key, sizeof(tx_key), tx_gpio);
        if (k) {
            keys[count++] = k;
        }
    }
    if (rx_gpio >= 0 && rx_gpio < GPIO_NUM_MAX && rx_gpio != tx_gpio && GPIO_IS_VALID_GPIO(rx_gpio)) {
        const char *k = claw_hw_key_gpio(rx_key, sizeof(rx_key), rx_gpio);
        if (k) {
            keys[count++] = k;
        }
    }

    const claw_hw_claim_config_t claim = {
        .owner = "board/console",
        .resources = keys,
        .resource_count = count,
    };
    esp_err_t err = claw_hw_registry_claim(registry, &claim, &s_console_claim);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to reserve console UART%d: %s",
                 CONFIG_ESP_CONSOLE_UART_NUM, esp_err_to_name(err));
    }
#else
    (void)registry;
#endif
}

static esp_err_t find_driver_ops(const claw_hw_board_group_t *group, board_entry_t *entry)
{
    if (group->device) {
        for (const esp_board_device_handle_t *handle = g_esp_board_device_handles; handle && handle->name; handle = handle->next) {
            if (strcmp(handle->name, group->name) == 0) {
                entry->init = handle->init;
                entry->deinit = handle->deinit;
                return entry->init && entry->deinit ? ESP_OK : ESP_ERR_NOT_FOUND;
            }
        }
        return ESP_ERR_NOT_FOUND;
    }
    const esp_board_periph_desc_t *desc = g_esp_board_peripherals;
    while (desc && desc->name && strcmp(desc->name, group->name) != 0) {
        desc = desc->next;
    }
    if (!desc || !desc->name) {
        return ESP_ERR_NOT_FOUND;
    }
    for (const esp_board_periph_entry_t *handle = g_esp_board_periph_handles; handle && handle->type; handle = handle->next) {
        if (strcmp(handle->type, desc->type) == 0 && handle->role == desc->role) {
            entry->init = handle->init;
            entry->deinit = handle->deinit;
            return entry->init && entry->deinit ? ESP_OK : ESP_ERR_NOT_FOUND;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

static esp_err_t set_hooks(const claw_hw_board_group_t *group)
{
    if (group->device) {
        return esp_board_device_set_ops(group->name, group->init, group->deinit);
    }
    return esp_board_periph_set_ops(group->name, group->init, group->deinit);
}

static void restore_hooks(size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        const claw_hw_board_group_t *group = &claw_hw_board_generated.groups[i];
        esp_err_t err = group->device ? esp_board_device_restore_ops(group->name) : esp_board_periph_restore_ops(group->name);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Restore ops of %s failed: %s", group->name, esp_err_to_name(err));
        }
    }
}

esp_err_t claw_hw_board_init(claw_hw_registry_handle_t registry)
{
    if (!registry || s_bridge) {
        return ESP_ERR_INVALID_STATE;
    }
    /* Board pre-init may replace driver ops in the handle tables; capture them afterwards. */
    esp_err_t err = esp_board_manager_prepare();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Board prepare failed: %s", esp_err_to_name(err));
        return err;
    }
    const claw_hw_board_config_t *board = &claw_hw_board_generated;
    board_bridge_t *bridge = calloc(1, sizeof(*bridge) + board->group_count * sizeof(board_entry_t));
    if (!bridge) {
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < board->group_count; ++i) {
        err = find_driver_ops(&board->groups[i], &bridge->entries[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "No Board Manager driver for %s", board->groups[i].name);
            free(bridge);
            return err;
        }
    }
    bridge_catalog_t *catalog = catalog_create(physical_catalog_size());
    if (!catalog) {
        free(bridge);
        return ESP_ERR_NO_MEM;
    }
    size_t hooked = 0;
    err = build_catalog(catalog);
    while (err == ESP_OK && hooked < board->group_count) {
        err = set_hooks(&board->groups[hooked]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Hook %s failed: %s", board->groups[hooked].name, esp_err_to_name(err));
            break;
        }
        ++hooked;
    }
    if (err == ESP_OK) {
        err = claw_hw_registry_register(registry, catalog->resources, catalog->count);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Registered %u resources", (unsigned)catalog->count);
        }
    }
    catalog_delete(catalog);
    if (err != ESP_OK) {
        restore_hooks(hooked);
        free(bridge);
        return err;
    }
    bridge->registry = registry;
    s_bridge = bridge;
    (void)board_get_lock();
    claim_console_uart(registry);
    return ESP_OK;
}

static esp_err_t claim_group(const claw_hw_board_group_t *group)
{
    board_entry_t *usage = &s_bridge->entries[group->group];
    if (usage->users) {
        return ESP_OK;
    }
    bridge_catalog_t *catalog = catalog_create(group->resource_count * RESOURCE_MAX_KEYS + 1);
    if (!catalog) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < group->resource_count && err == ESP_OK; ++i) {
        err = add_board_resource(catalog, &group->resources[i]);
    }
    if (err == ESP_OK && group->board_owned) {
        err = catalog_add_device(catalog, group);
    }
    if (err == ESP_OK && catalog->count) {
        const claw_hw_claim_config_t claim = {.owner = group->name, .resources = catalog->names, .resource_count = catalog->count};
        err = claw_hw_registry_claim(s_bridge->registry, &claim, &usage->claim);
    }
    catalog_delete(catalog);
    return err;
}

static void release_group(board_entry_t *usage)
{
    if (!usage->claim) {
        return;
    }
    esp_err_t err = claw_hw_registry_release(s_bridge->registry, usage->claim);
    if (err == ESP_OK) {
        usage->claim = CLAW_HW_CLAIM_INVALID;
    } else {
        ESP_LOGE(TAG, "Release failed: %s", esp_err_to_name(err));
    }
}

/* Called by Board Manager only when it creates or destroys the actual driver. */
esp_err_t claw_hw_board_driver_init(size_t index, void *config, int size, void **handle)
{
    if (!s_bridge || index >= claw_hw_board_generated.group_count) {
        return ESP_ERR_INVALID_STATE;
    }
    SemaphoreHandle_t lock = board_get_lock();
    xSemaphoreTakeRecursive(lock, portMAX_DELAY);
    const claw_hw_board_group_t *group = &claw_hw_board_generated.groups[index];
    esp_err_t err = claim_group(group);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Claim for %s failed: %s", group->name, esp_err_to_name(err));
        xSemaphoreGiveRecursive(lock);
        return err;
    }
    board_entry_t *usage = &s_bridge->entries[group->group];
    err = s_bridge->entries[index].init(config, size, handle);
    if (err == ESP_OK) {
        ++usage->users;
    } else if (!usage->users) {
        release_group(usage);
    }
    xSemaphoreGiveRecursive(lock);
    return err;
}

esp_err_t claw_hw_board_driver_deinit(size_t index, void *handle)
{
    if (!s_bridge || index >= claw_hw_board_generated.group_count) {
        return ESP_ERR_INVALID_STATE;
    }
    SemaphoreHandle_t lock = board_get_lock();
    xSemaphoreTakeRecursive(lock, portMAX_DELAY);
    const claw_hw_board_group_t *group = &claw_hw_board_generated.groups[index];
    if (group->device && !group->board_owned) {
        char key[CLAW_HW_KEY_SIZE];
        const char *access = claw_hw_key_device(key, sizeof(key), group->name);
        if (!access) {
            xSemaphoreGiveRecursive(lock);
            return ESP_ERR_INVALID_ARG;
        }
        size_t count = 0;
        claw_hw_entry_t entry;
        esp_err_t err = claw_hw_registry_query(s_bridge->registry, access, &entry, 1, &count);
        if (err == ESP_ERR_INVALID_SIZE || (err == ESP_OK && entry.users)) {
            xSemaphoreGiveRecursive(lock);
            return ESP_ERR_INVALID_STATE;
        }
    }
    esp_err_t err = s_bridge->entries[index].deinit(handle);
    if (err == ESP_OK) {
        board_entry_t *usage = &s_bridge->entries[group->group];
        if (usage->users && --usage->users == 0) {
            release_group(usage);
        }
    }
    xSemaphoreGiveRecursive(lock);
    return err;
}
