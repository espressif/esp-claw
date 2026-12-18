/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_driver_i2c.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "claw_lua_hw.h"
#include "driver/gpio.h"
#include "soc/soc_caps.h"

#define LUA_DRIVER_I2C_BUS_METATABLE    "i2c.bus"
#define LUA_DRIVER_I2C_DEVICE_METATABLE "i2c.device"
#define LUA_DRIVER_I2C_DEFAULT_FREQ_HZ  400000U
#define LUA_DRIVER_I2C_DEFAULT_TIMEOUT_MS 1000
#define LUA_DRIVER_I2C_PROBE_TIMEOUT_MS 50
#define LUA_DRIVER_I2C_SCAN_MAX         128
#define LUA_DRIVER_I2C_RW_MAX_LEN       4096
#define LUA_DRIVER_I2C_NO_MEM_ADDR      (-1)

static claw_lua_hw_once_mutex_t s_i2c_lock;
static bool s_lua_owned_ports[SOC_I2C_NUM];

static SemaphoreHandle_t lua_driver_i2c_get_lock(void)
{
    return claw_lua_hw_once_mutex(&s_i2c_lock);
}

typedef struct lua_driver_i2c_bus {
    claw_lua_hw_handle_t base;
    i2c_master_bus_handle_t bus;
    int port;
    bool external_owned;
    unsigned devices;
    uint32_t frequency;
    int timeout_ms;
    claw_lua_hw_lease_t lease;
} lua_driver_i2c_bus_ud_t;

typedef struct {
    claw_lua_hw_handle_t base;
    i2c_master_dev_handle_t dev;
    uint8_t addr;
    int timeout_ms;
    lua_driver_i2c_bus_ud_t *parent;
    claw_lua_hw_lease_t lease;
} lua_driver_i2c_device_ud_t;

static lua_driver_i2c_bus_ud_t *lua_driver_i2c_bus_get_ud(lua_State *L, int idx)
{
    lua_driver_i2c_bus_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_I2C_BUS_METATABLE);
    if (!ud->bus) {
        luaL_error(L, "i2c.bus: closed handle");
    }
    return ud;
}

static lua_driver_i2c_device_ud_t *lua_driver_i2c_device_get_ud(lua_State *L, int idx)
{
    lua_driver_i2c_device_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_I2C_DEVICE_METATABLE);
    if (!ud->dev) {
        luaL_error(L, "i2c.device: closed handle");
    }
    return ud;
}

i2c_master_bus_handle_t lua_driver_i2c_ref_bus(lua_State *L, int index, int *port, lua_driver_i2c_bus_handle_t *owner)
{
    if (!port || !owner) {
        luaL_error(L, "i2c ref_bus: invalid output pointers");
    }
    lua_driver_i2c_bus_ud_t *bus = lua_driver_i2c_bus_get_ud(L, index);
    ++bus->devices;
    *port = bus->port;
    *owner = bus;
    return bus->bus;
}

void lua_driver_i2c_unref_bus(lua_driver_i2c_bus_handle_t owner)
{
    if (owner && owner->devices > 0) {
        --owner->devices;
    }
}

static int lua_driver_i2c_mem_addr(lua_State *L, int idx)
{
    if (lua_isnoneornil(L, idx)) {
        return LUA_DRIVER_I2C_NO_MEM_ADDR;
    }
    return (int)claw_lua_hw_check_int_range(L, idx, 0, 0xFF, "mem_addr");
}

static esp_err_t lua_driver_i2c_bus_release(void *raw)
{
    lua_driver_i2c_bus_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    /* Keep the bus open if child devices or external sensor modules still hold references. */
    if (ud->devices > 0) {
        return ESP_ERR_INVALID_STATE;
    }
    claw_lua_guard_detach(&ud->base.guard);
    ud->base.closing = true;
    if (ud->bus && !ud->external_owned) {
        esp_err_t err = i2c_del_master_bus(ud->bus);
        if (err != ESP_OK) {
            return err;
        }
        SemaphoreHandle_t lock = lua_driver_i2c_get_lock();
        xSemaphoreTake(lock, portMAX_DELAY);
        if (ud->port >= 0 && ud->port < SOC_I2C_NUM) {
            s_lua_owned_ports[ud->port] = false;
        }
        xSemaphoreGive(lock);
        ud->bus = NULL;
    }
    ud->bus = NULL;
    return claw_lua_hw_release(&ud->lease);
}

static esp_err_t lua_driver_i2c_device_release(void *raw)
{
    lua_driver_i2c_device_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    claw_lua_guard_detach(&ud->base.guard);
    ud->base.closing = true;
    esp_err_t first_err = ESP_OK;
    if (ud->dev) {
        esp_err_t err = i2c_master_bus_rm_device(ud->dev);
        if (err == ESP_OK) {
            ud->dev = NULL;
        } else {
            first_err = err;
        }
    }
    if (!ud->dev) {
        esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
        if (rel_err == ESP_OK && ud->parent) {
            if (ud->parent->devices > 0) {
                ud->parent->devices--;
            }
            ud->parent = NULL;
        } else if (first_err == ESP_OK) {
            first_err = rel_err;
        }
    }
    return first_err;
}

static int lua_driver_i2c_bus_probe(lua_State *L)
{
    lua_driver_i2c_bus_ud_t *ud = lua_driver_i2c_bus_get_ud(L, 1);
    lua_Integer addr = claw_lua_hw_check_int_range(L, 2, 0, 0x7F, "i2c address");
    lua_Integer timeout_ms = lua_isnoneornil(L, 3)
                             ? LUA_DRIVER_I2C_PROBE_TIMEOUT_MS
                             : claw_lua_hw_check_int_range(L, 3, 1, INT32_MAX, "i2c timeout_ms");
    lua_pushboolean(L, i2c_master_probe(ud->bus, (uint16_t)addr, (int)timeout_ms) == ESP_OK);
    return 1;
}

static int lua_driver_i2c_bus_reset(lua_State *L)
{
    lua_driver_i2c_bus_ud_t *ud = lua_driver_i2c_bus_get_ud(L, 1);
    claw_lua_hw_check_err(L, i2c_master_bus_reset(ud->bus), "i2c bus reset");
    return 0;
}

static int lua_driver_i2c_bus_scan(lua_State *L)
{
    lua_driver_i2c_bus_ud_t *ud = lua_driver_i2c_bus_get_ud(L, 1);
    uint8_t buf[LUA_DRIVER_I2C_SCAN_MAX];
    uint8_t count = 0;
    for (int addr = 1; addr < 127; ++addr) {
        claw_lua_runtime_check_interrupt(L);
        if (i2c_master_probe(ud->bus, addr, LUA_DRIVER_I2C_PROBE_TIMEOUT_MS) == ESP_OK) {
            buf[count++] = addr;
        }
    }
    lua_createtable(L, count, 0);
    for (uint8_t i = 0; i < count; i++) {
        lua_pushinteger(L, buf[i]);
        lua_rawseti(L, -2, i + 1);
    }
    return 1;
}

static int lua_driver_i2c_bus_device(lua_State *L)
{
    static const char *const s_dev_opt_keys[] = {
        "clk_speed",
        "scl_wait_us",
        "timeout_ms",
        "disable_ack_check",
        NULL
    };

    lua_driver_i2c_bus_ud_t *ud = lua_driver_i2c_bus_get_ud(L, 1);
    lua_Integer addr = claw_lua_hw_check_int_range(L, 2, 0, 0x7F, "i2c address");
    lua_Integer clk_speed = 0;
    uint32_t scl_wait_us = 0;
    int timeout_ms = ud->timeout_ms > 0 ? ud->timeout_ms : LUA_DRIVER_I2C_DEFAULT_TIMEOUT_MS;
    bool disable_ack_check = false;

    if (lua_istable(L, 3)) {
        claw_lua_hw_check_table_keys(L, 3, s_dev_opt_keys, "i2c.device");

        clk_speed = claw_lua_hw_opt_int_field(L, 3, "clk_speed", 0, 0, UINT32_MAX);
        scl_wait_us = (uint32_t)claw_lua_hw_opt_int_field(L, 3, "scl_wait_us", 0, 0, INT32_MAX);
        timeout_ms = (int)claw_lua_hw_opt_int_field(L, 3, "timeout_ms", timeout_ms, 1, INT32_MAX);
        disable_ack_check = claw_lua_hw_opt_bool_field(L, 3, "disable_ack_check", false);
    } else if (!lua_isnoneornil(L, 3)) {
        clk_speed = claw_lua_hw_check_int_range(L, 3, 0, UINT32_MAX, "i2c clk_speed");
    }

    lua_driver_i2c_device_ud_t *dud = lua_newuserdata(L, sizeof(*dud));
    *dud = (lua_driver_i2c_device_ud_t) {
        .addr = (uint8_t)addr,
        .timeout_ms = timeout_ms,
    };
    claw_lua_hw_handle_init(L, &dud->base, LUA_DRIVER_I2C_DEVICE_METATABLE, lua_driver_i2c_device_release);
    char key[CLAW_HW_KEY_SIZE];
    const char *keys[] = { claw_hw_key_i2c_addr(key, sizeof(key), ud->port, (int)addr) };
    esp_err_t err = claw_lua_hw_claim(L, &dud->lease, NULL, keys, 1);
    claw_lua_hw_check_err(L, err, "i2c address claim");
    /* Keep the bus alive while this device uses it. */
    lua_pushvalue(L, 1);
    lua_setuservalue(L, -2);
    dud->parent = ud;
    ud->devices++;
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = (uint16_t)addr,
        .scl_speed_hz = clk_speed > 0 ? (uint32_t)clk_speed : ud->frequency,
        .scl_wait_us = scl_wait_us,
        .flags.disable_ack_check = disable_ack_check ? 1U : 0U,
    };
    err = i2c_master_bus_add_device(ud->bus, &cfg, &dud->dev);
    if (err != ESP_OK) {
        (void)lua_driver_i2c_device_release(dud);
        claw_lua_hw_check_err(L, err, "i2c device create");
    }
    claw_lua_hw_handle_attach(L, &dud->base);
    return 1;
}

static int lua_driver_i2c_device_address(lua_State *L)
{
    lua_driver_i2c_device_ud_t *ud = lua_driver_i2c_device_get_ud(L, 1);
    lua_pushinteger(L, ud->addr);
    return 1;
}

static esp_err_t lua_i2c_read(i2c_master_dev_handle_t dev, int address, size_t size, uint8_t *data, int timeout_ms)
{
    if (address < 0) {
        return i2c_master_receive(dev, data, size, timeout_ms);
    }
    uint8_t reg = (uint8_t)address;
    return i2c_master_transmit_receive(dev, &reg, 1, data, size, timeout_ms);
}

static esp_err_t lua_i2c_write(i2c_master_dev_handle_t dev, int address, size_t size, const uint8_t *data, int timeout_ms)
{
    if (address < 0) {
        return i2c_master_transmit(dev, data, size, timeout_ms);
    }
    uint8_t reg = (uint8_t)address;
    if (size == 0) {
        return i2c_master_transmit(dev, &reg, 1, timeout_ms);
    }
    i2c_master_transmit_multi_buffer_info_t buffers[] = {
        { .write_buffer = &reg, .buffer_size = 1 },
        { .write_buffer = (uint8_t *)data, .buffer_size = size },
    };
    return i2c_master_multi_buffer_transmit(dev, buffers, 2, timeout_ms);
}

static const uint8_t *lua_driver_i2c_parse_bytes(lua_State *L, int idx, size_t *out_len)
{
    const uint8_t *data = claw_lua_hw_parse_bytes(L, idx, LUA_DRIVER_I2C_RW_MAX_LEN, out_len);
    if (*out_len > LUA_DRIVER_I2C_RW_MAX_LEN) {
        luaL_error(L, "i2c data length must be 0-%d", LUA_DRIVER_I2C_RW_MAX_LEN);
    }
    return data;
}

static int lua_driver_i2c_device_read_byte(lua_State *L)
{
    lua_driver_i2c_device_ud_t *ud = lua_driver_i2c_device_get_ud(L, 1);
    int mem_addr = lua_driver_i2c_mem_addr(L, 2);
    uint8_t data = 0;
    esp_err_t err = lua_i2c_read(ud->dev, mem_addr, 1, &data, ud->timeout_ms);
    claw_lua_hw_check_err(L, err, "i2c read_byte");
    lua_pushinteger(L, data);
    return 1;
}

static int lua_driver_i2c_device_read(lua_State *L)
{
    lua_driver_i2c_device_ud_t *ud = lua_driver_i2c_device_get_ud(L, 1);
    lua_Integer len = claw_lua_hw_check_int_range(L, 2, 1, LUA_DRIVER_I2C_RW_MAX_LEN, "i2c len");
    int mem_addr = lua_driver_i2c_mem_addr(L, 3);

    luaL_Buffer b;
    uint8_t *buf = (uint8_t *)luaL_buffinitsize(L, &b, (size_t)len);
    esp_err_t err = lua_i2c_read(ud->dev, mem_addr, (size_t)len, buf, ud->timeout_ms);
    claw_lua_hw_check_err(L, err, "i2c read");
    luaL_pushresultsize(&b, (size_t)len);
    return 1;
}

static int lua_driver_i2c_device_write_byte(lua_State *L)
{
    lua_driver_i2c_device_ud_t *ud = lua_driver_i2c_device_get_ud(L, 1);
    uint8_t data = (uint8_t)claw_lua_hw_check_int_range(L, 2, 0, 0xFF, "i2c value");
    int mem_addr = lua_driver_i2c_mem_addr(L, 3);

    esp_err_t err = lua_i2c_write(ud->dev, mem_addr, 1, &data, ud->timeout_ms);
    claw_lua_hw_check_err(L, err, "i2c write_byte");
    return 0;
}

static int lua_driver_i2c_device_write(lua_State *L)
{
    lua_driver_i2c_device_ud_t *ud = lua_driver_i2c_device_get_ud(L, 1);
    int mem_addr = lua_driver_i2c_mem_addr(L, 3);
    size_t data_len = 0;
    const uint8_t *data = lua_driver_i2c_parse_bytes(L, 2, &data_len);

    if (data_len == 0 && mem_addr < 0) {
        return 0;
    }

    esp_err_t err = lua_i2c_write(ud->dev, mem_addr, data_len, data, ud->timeout_ms);
    claw_lua_hw_check_err(L, err, "i2c write");
    return 0;
}

static int lua_driver_i2c_device_write_read(lua_State *L)
{
    lua_driver_i2c_device_ud_t *ud = lua_driver_i2c_device_get_ud(L, 1);
    size_t tx_len = 0;
    const uint8_t *tx_data = lua_driver_i2c_parse_bytes(L, 2, &tx_len);
    if (tx_len == 0) {
        return luaL_error(L, "i2c write_read tx_data must not be empty");
    }
    lua_Integer rx_len = claw_lua_hw_check_int_range(L, 3, 1, LUA_DRIVER_I2C_RW_MAX_LEN, "i2c rx_len");
    int timeout_ms = lua_isnoneornil(L, 4)
                     ? ud->timeout_ms
                     : (int)claw_lua_hw_check_int_range(L, 4, 1, INT32_MAX, "i2c timeout_ms");

    luaL_Buffer b;
    uint8_t *rx_buf = (uint8_t *)luaL_buffinitsize(L, &b, (size_t)rx_len);
    esp_err_t err = i2c_master_transmit_receive(ud->dev, tx_data, tx_len, rx_buf, (size_t)rx_len, timeout_ms);
    claw_lua_hw_check_err(L, err, "i2c write_read");
    luaL_pushresultsize(&b, (size_t)rx_len);
    return 1;
}

static int lua_driver_i2c_new(lua_State *L)
{
    static const char *const s_bus_opt_keys[] = {
        "freq_hz",
        "internal_pullup",
        "glitch_ignore_cnt",
        "timeout_ms",
        NULL
    };

    lua_Integer port = claw_lua_hw_check_int_range(L, 1, 0, SOC_I2C_NUM - 1, "i2c port");
    lua_Integer sda = claw_lua_hw_check_int_range(L, 2, 0, SOC_GPIO_PIN_COUNT - 1, "i2c sda");
    lua_Integer scl = claw_lua_hw_check_int_range(L, 3, 0, SOC_GPIO_PIN_COUNT - 1, "i2c scl");
    luaL_argcheck(L, GPIO_IS_VALID_OUTPUT_GPIO((int)sda), 2, "invalid SDA GPIO");
    luaL_argcheck(L, GPIO_IS_VALID_OUTPUT_GPIO((int)scl), 3, "invalid SCL GPIO");
    luaL_argcheck(L, sda != scl, 3, "SDA and SCL must be different GPIOs");

    lua_Integer freq = LUA_DRIVER_I2C_DEFAULT_FREQ_HZ;
    bool internal_pullup = true;
    uint8_t glitch_ignore_cnt = 7;
    int timeout_ms = LUA_DRIVER_I2C_DEFAULT_TIMEOUT_MS;

    if (lua_istable(L, 4)) {
        claw_lua_hw_check_table_keys(L, 4, s_bus_opt_keys, "i2c.new");

        freq = claw_lua_hw_opt_int_field(L, 4, "freq_hz", LUA_DRIVER_I2C_DEFAULT_FREQ_HZ, 1, UINT32_MAX);
        internal_pullup = claw_lua_hw_opt_bool_field(L, 4, "internal_pullup", true);
        glitch_ignore_cnt = (uint8_t)claw_lua_hw_opt_int_field(L, 4, "glitch_ignore_cnt", 7, 0, 15);
        timeout_ms = (int)claw_lua_hw_opt_int_field(
                         L, 4, "timeout_ms", LUA_DRIVER_I2C_DEFAULT_TIMEOUT_MS, 1, INT32_MAX);
    } else if (!lua_isnoneornil(L, 4)) {
        freq = claw_lua_hw_check_int_range(L, 4, 1, UINT32_MAX, "i2c freq_hz");
    }

    i2c_master_bus_config_t conf = {
        .i2c_port = (int)port, .sda_io_num = (int)sda, .scl_io_num = (int)scl,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = glitch_ignore_cnt,
        .flags.enable_internal_pullup = internal_pullup ? 1U : 0U,
    };

    lua_driver_i2c_bus_ud_t *ud = lua_newuserdata(L, sizeof(*ud));
    *ud = (lua_driver_i2c_bus_ud_t) {
        .port = (int)port,
        .frequency = (uint32_t)freq,
        .timeout_ms = timeout_ms,
    };
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_I2C_BUS_METATABLE, lua_driver_i2c_bus_release);
    char keys_buf[3][CLAW_HW_KEY_SIZE];
    const char *keys[] = {
        claw_hw_key_i2c_controller(keys_buf[0], sizeof(keys_buf[0]), (int)port),
        claw_hw_key_gpio(keys_buf[1], sizeof(keys_buf[1]), (int)sda),
        claw_hw_key_gpio(keys_buf[2], sizeof(keys_buf[2]), (int)scl),
    };
    esp_err_t err = claw_lua_hw_claim(L, &ud->lease, NULL, keys, 3);
    claw_lua_hw_check_err(L, err, "i2c bus claim");

    SemaphoreHandle_t lock = lua_driver_i2c_get_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    i2c_master_bus_handle_t existing = NULL;
    if (s_lua_owned_ports[port] || i2c_master_get_bus_handle((i2c_port_t)port, &existing) == ESP_OK) {
        xSemaphoreGive(lock);
        (void)lua_driver_i2c_bus_release(ud);
        return luaL_error(L, "I2C bus already initialized; use i2c.borrow");
    }
    s_lua_owned_ports[port] = true;
    xSemaphoreGive(lock);

    err = i2c_new_master_bus(&conf, &ud->bus);
    if (err != ESP_OK) {
        xSemaphoreTake(lock, portMAX_DELAY);
        s_lua_owned_ports[port] = false;
        xSemaphoreGive(lock);
        (void)lua_driver_i2c_bus_release(ud);
        claw_lua_hw_check_err(L, err, "i2c.new");
    }
    claw_lua_hw_handle_attach(L, &ud->base);
    return 1;
}

static int lua_driver_i2c_borrow(lua_State *L)
{
    lua_Integer port = claw_lua_hw_check_int_range(L, 1, 0, SOC_I2C_NUM - 1, "i2c port");

    lua_driver_i2c_bus_ud_t *ud = lua_newuserdata(L, sizeof(*ud));
    *ud = (lua_driver_i2c_bus_ud_t) {
        .port = (int)port,
        .external_owned = true,
        .frequency = LUA_DRIVER_I2C_DEFAULT_FREQ_HZ,
        .timeout_ms = LUA_DRIVER_I2C_DEFAULT_TIMEOUT_MS,
    };
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_I2C_BUS_METATABLE, lua_driver_i2c_bus_release);

    SemaphoreHandle_t lock = lua_driver_i2c_get_lock();
    xSemaphoreTake(lock, portMAX_DELAY);
    bool lua_owned = s_lua_owned_ports[port];
    esp_err_t err = lua_owned ? ESP_ERR_INVALID_STATE : i2c_master_get_bus_handle((i2c_port_t)port, &ud->bus);
    xSemaphoreGive(lock);
    if (lua_owned) {
        return luaL_error(L, "cannot borrow an I2C bus created by i2c.new");
    }
    if (err != ESP_OK || !ud->bus) {
        (void)lua_driver_i2c_bus_release(ud);
        return luaL_error(L, "I2C provider has no initialized bus");
    }
    claw_lua_hw_handle_attach(L, &ud->base);
    return 1;
}

static int lua_driver_i2c_bus_info(lua_State *L)
{
    lua_driver_i2c_bus_ud_t *ud = lua_driver_i2c_bus_get_ud(L, 1);
    lua_newtable(L);
    lua_pushinteger(L, ud->port);
    lua_setfield(L, -2, "port");
    lua_pushinteger(L, ud->frequency);
    lua_setfield(L, -2, "freq_hz");
    lua_pushboolean(L, ud->external_owned);
    lua_setfield(L, -2, "borrowed");
    lua_pushinteger(L, (lua_Integer)ud->devices);
    lua_setfield(L, -2, "device_count");
    lua_pushinteger(L, ud->timeout_ms);
    lua_setfield(L, -2, "timeout_ms");
    return 1;
}

static int lua_driver_i2c_device_info(lua_State *L)
{
    lua_driver_i2c_device_ud_t *ud = lua_driver_i2c_device_get_ud(L, 1);
    lua_newtable(L);
    lua_pushinteger(L, ud->addr);
    lua_setfield(L, -2, "address");
    lua_pushinteger(L, ud->parent ? ud->parent->port : -1);
    lua_setfield(L, -2, "port");
    lua_pushinteger(L, ud->timeout_ms);
    lua_setfield(L, -2, "timeout_ms");
    return 1;
}

int luaopen_i2c(lua_State *L)
{
    static const luaL_Reg s_bus_methods[] = {
        {"scan", lua_driver_i2c_bus_scan},
        {"probe", lua_driver_i2c_bus_probe},
        {"reset", lua_driver_i2c_bus_reset},
        {"device", lua_driver_i2c_bus_device},
        {"info", lua_driver_i2c_bus_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_dev_methods[] = {
        {"read_byte", lua_driver_i2c_device_read_byte},
        {"read", lua_driver_i2c_device_read},
        {"write_byte", lua_driver_i2c_device_write_byte},
        {"write", lua_driver_i2c_device_write},
        {"write_read", lua_driver_i2c_device_write_read},
        {"address", lua_driver_i2c_device_address},
        {"info", lua_driver_i2c_device_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_lib[] = {
        {"borrow", lua_driver_i2c_borrow},
        {"new", lua_driver_i2c_new},
        {NULL, NULL}
    };
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_I2C_BUS_METATABLE, s_bus_methods, NULL);
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_I2C_DEVICE_METATABLE, s_dev_methods, NULL);
    luaL_newlib(L, s_lib);
    return 1;
}

esp_err_t lua_driver_i2c_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "i2c", luaopen_i2c, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_driver_i2c_desc, "i2c", lua_driver_i2c_register);
