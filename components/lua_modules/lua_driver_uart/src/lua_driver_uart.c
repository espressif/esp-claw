/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_driver_uart.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "claw_lua_hw.h"
#include "claw_lua_module.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "hal/uart_types.h"
#include "lauxlib.h"
#include "soc/soc_caps.h"

#define LUA_DRIVER_UART_METATABLE           "uart.port"
#define LUA_DRIVER_UART_RX_BUF_DEFAULT      1024
#define LUA_DRIVER_UART_MIN_BUF_SIZE        256
#define LUA_DRIVER_UART_MAX_BUF_SIZE        65536
#define LUA_DRIVER_UART_TX_BUF_DEFAULT      0
#define LUA_DRIVER_UART_MAX_READ_LEN        4096
#define LUA_DRIVER_UART_MAX_LINE_LEN        1024
#define LUA_DRIVER_UART_MAX_DELIM_LEN       32
#define LUA_DRIVER_UART_STASH_SIZE          256
#define LUA_DRIVER_UART_WAIT_SLICE_MS       20U
#define LUA_DRIVER_UART_DEF_WAIT_MS         1000
#define LUA_DRIVER_UART_DEF_FLOW_THRESH     122

static const char *TAG = "lua_uart";

typedef struct {
    claw_lua_hw_handle_t base;
    claw_lua_hw_lease_t lease;
    uart_port_t port;
    uint32_t baud_rate;
    int tx_gpio;
    int rx_gpio;
    int rts_gpio;
    int cts_gpio;
    bool installed;
    uint8_t rx_stash[LUA_DRIVER_UART_STASH_SIZE];
    size_t stash_head;
    size_t stash_len;
} lua_driver_uart_ud_t;

static void lua_driver_uart_reset_pin_if_exclusive(const lua_driver_uart_ud_t *ud, int pin)
{
    if (pin < 0 || !ud->lease.registry) {
        return;
    }
    char key[CLAW_HW_KEY_SIZE];
    const char *res = claw_hw_key_gpio(key, sizeof(key), pin);
    if (!res) {
        return;
    }
    claw_hw_entry_t entry;
    size_t count = 0;
    if (claw_hw_registry_query(ud->lease.registry, res, &entry, 1, &count) == ESP_OK && entry.users <= 1) {
        esp_err_t err = gpio_reset_pin(pin);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "reset GPIO%d failed: %s", pin, esp_err_to_name(err));
        }
    }
}

static esp_err_t lua_driver_uart_destroy(void *raw)
{
    lua_driver_uart_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);

    esp_err_t first_err = ESP_OK;
    if (ud->installed) {
        esp_err_t err = uart_driver_delete(ud->port);
        if (err == ESP_OK) {
            ud->installed = false;
            const int pins[4] = { ud->tx_gpio, ud->rx_gpio, ud->rts_gpio, ud->cts_gpio };
            for (size_t i = 0; i < 4; ++i) {
                if (pins[i] < 0) {
                    continue;
                }
                bool dup = false;
                for (size_t j = 0; j < i; ++j) {
                    if (pins[j] == pins[i]) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    lua_driver_uart_reset_pin_if_exclusive(ud, pins[i]);
                }
            }
        } else {
            first_err = err;
            ESP_LOGE(TAG, "delete port failed: %s", esp_err_to_name(err));
        }
    }
    ud->stash_head = 0;
    ud->stash_len = 0;
    if (!ud->installed) {
        esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
        if (first_err == ESP_OK) {
            first_err = rel_err;
        }
    }
    return first_err;
}

static lua_driver_uart_ud_t *lua_driver_uart_get_ud(lua_State *L, int idx)
{
    lua_driver_uart_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_UART_METATABLE);
    if (!ud->installed) {
        luaL_error(L, "uart.port: closed handle");
    }
    return ud;
}

static uint32_t lua_driver_uart_timeout_ms(lua_State *L, int idx, uint32_t def)
{
    if (lua_isnoneornil(L, idx)) {
        return def;
    }
    return (uint32_t)claw_lua_hw_check_int_range(L, idx, 0, INT32_MAX, "uart timeout");
}

static TickType_t lua_driver_uart_ms_to_ticks(uint32_t ms)
{
    if (ms == 0) {
        return 0;
    }
    uint64_t ticks = ((uint64_t)ms + portTICK_PERIOD_MS - 1ULL) / portTICK_PERIOD_MS;
    if (ticks == 0) {
        ticks = 1;
    }
    if (ticks >= (uint64_t)portMAX_DELAY) {
        ticks = (uint64_t)portMAX_DELAY - 1ULL;
    }
    return (TickType_t)ticks;
}

static uint32_t lua_driver_uart_slice_ms(lua_State *L, int64_t deadline_us, bool *out_expired)
{
    *out_expired = false;
    claw_lua_runtime_check_interrupt(L);
    int64_t now = esp_timer_get_time();
    if (now >= deadline_us) {
        *out_expired = true;
        return 0;
    }
    uint32_t rem_ms = (uint32_t)((deadline_us - now + 999LL) / 1000LL);
    rem_ms = claw_lua_runtime_remaining_ms(L, rem_ms);
    if (rem_ms == 0) {
        claw_lua_runtime_check_interrupt(L);
        *out_expired = true;
        return 0;
    }
    return rem_ms < LUA_DRIVER_UART_WAIT_SLICE_MS ? rem_ms : LUA_DRIVER_UART_WAIT_SLICE_MS;
}

static int lua_driver_uart_check_opt_gpio(lua_State *L, int idx, const char *name, bool need_output)
{
    if (lua_isnoneornil(L, idx)) {
        return UART_PIN_NO_CHANGE;
    }
    lua_Integer pin = luaL_checkinteger(L, idx);
    if (pin < 0 || pin >= SOC_GPIO_PIN_COUNT || !GPIO_IS_VALID_GPIO((int)pin) ||
            (need_output && !GPIO_IS_VALID_OUTPUT_GPIO((int)pin))) {
        luaL_error(L, "uart invalid %s GPIO", name);
    }
    return (int)pin;
}

static int lua_driver_uart_new(lua_State *L)
{
    static const char *const s_uart_opt_keys[] = {
        "data_bits", "parity", "stop_bits", "rx_buf_size", "tx_buf_size",
        "rts", "cts", "flow_ctrl", NULL
    };
    static const uart_word_length_t s_data_bits_vals[] = {
        UART_DATA_5_BITS, UART_DATA_6_BITS, UART_DATA_7_BITS, UART_DATA_8_BITS
    };
    static const char *const s_parity_names[] = { "none", "even", "odd", NULL };
    static const uart_parity_t s_parity_vals[] = {
        UART_PARITY_DISABLE, UART_PARITY_EVEN, UART_PARITY_ODD
    };
    static const char *const s_flow_names[] = { "none", "rts", "cts", "rts_cts", NULL };
    static const uart_hw_flowcontrol_t s_flow_vals[] = {
        UART_HW_FLOWCTRL_DISABLE, UART_HW_FLOWCTRL_RTS, UART_HW_FLOWCTRL_CTS, UART_HW_FLOWCTRL_CTS_RTS
    };

    lua_Integer port_num = claw_lua_hw_check_int_range(L, 1, 0, UART_NUM_MAX - 1, "uart port");
    int tx = lua_driver_uart_check_opt_gpio(L, 2, "TX", true);
    int rx = lua_driver_uart_check_opt_gpio(L, 3, "RX", false);
    if (tx == UART_PIN_NO_CHANGE && rx == UART_PIN_NO_CHANGE) {
        return luaL_error(L, "uart.new: tx and rx cannot both be nil");
    }
    lua_Integer baud = claw_lua_hw_check_int_range(L, 4, 1, INT_MAX, "uart baud");

    uart_word_length_t data_bits = UART_DATA_8_BITS;
    uart_parity_t parity = UART_PARITY_DISABLE;
    uart_stop_bits_t stop_bits = UART_STOP_BITS_1;
    uart_hw_flowcontrol_t flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    int rx_buf_size = LUA_DRIVER_UART_RX_BUF_DEFAULT;
    int tx_buf_size = LUA_DRIVER_UART_TX_BUF_DEFAULT;
    int rts = UART_PIN_NO_CHANGE;
    int cts = UART_PIN_NO_CHANGE;

    if (!lua_isnoneornil(L, 5)) {
        luaL_checktype(L, 5, LUA_TTABLE);
        claw_lua_hw_check_table_keys(L, 5, s_uart_opt_keys, "uart.new");

        lua_Integer db = claw_lua_hw_opt_int_field(L, 5, "data_bits", 8, 5, 8);
        data_bits = s_data_bits_vals[db - 5];
        parity = s_parity_vals[claw_lua_hw_opt_enum_field(L, 5, "parity", s_parity_names, 0)];
        lua_Integer sb = claw_lua_hw_opt_int_field(L, 5, "stop_bits", 1, 1, 2);
        stop_bits = (sb == 2) ? UART_STOP_BITS_2 : UART_STOP_BITS_1;
        rx_buf_size = (int)claw_lua_hw_opt_int_field(
                          L, 5, "rx_buf_size", LUA_DRIVER_UART_RX_BUF_DEFAULT,
                          LUA_DRIVER_UART_MIN_BUF_SIZE, LUA_DRIVER_UART_MAX_BUF_SIZE);
        tx_buf_size = (int)claw_lua_hw_opt_int_field(
                          L, 5, "tx_buf_size", LUA_DRIVER_UART_TX_BUF_DEFAULT, 0, LUA_DRIVER_UART_MAX_BUF_SIZE);
        if (tx_buf_size != 0 && tx_buf_size < LUA_DRIVER_UART_MIN_BUF_SIZE) {
            return luaL_error(L, "uart tx_buf_size must be 0 or %d-%d",
                              LUA_DRIVER_UART_MIN_BUF_SIZE, LUA_DRIVER_UART_MAX_BUF_SIZE);
        }

        lua_getfield(L, 5, "rts");
        rts = lua_driver_uart_check_opt_gpio(L, -1, "RTS", true);
        lua_pop(L, 1);

        lua_getfield(L, 5, "cts");
        cts = lua_driver_uart_check_opt_gpio(L, -1, "CTS", false);
        lua_pop(L, 1);

        flow_ctrl = s_flow_vals[claw_lua_hw_opt_enum_field(L, 5, "flow_ctrl", s_flow_names, 0)];
    }

    uart_config_t cfg = {
        .baud_rate = (int)baud,
        .data_bits = data_bits,
        .parity = parity,
        .stop_bits = stop_bits,
        .flow_ctrl = flow_ctrl,
        .rx_flow_ctrl_thresh = LUA_DRIVER_UART_DEF_FLOW_THRESH,
        .source_clk = UART_SCLK_DEFAULT,
    };

    lua_driver_uart_ud_t *ud = lua_newuserdata(L, sizeof(*ud));
    memset(ud, 0, sizeof(*ud));
    ud->port = (uart_port_t)port_num;
    ud->baud_rate = (uint32_t)baud;
    ud->tx_gpio = tx;
    ud->rx_gpio = rx;
    ud->rts_gpio = rts;
    ud->cts_gpio = cts;
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_UART_METATABLE, lua_driver_uart_destroy);

    char key_buf[5][CLAW_HW_KEY_SIZE];
    const char *keys[5];
    size_t key_count = 0;
    keys[key_count++] = claw_hw_key_uart_bus(key_buf[0], sizeof(key_buf[0]), ud->port);

    /* Single-wire mode shares one GPIO for TX and RX; deduplicate active pins before claiming. */
    const int pins[4] = { tx, rx, rts, cts };
    for (size_t i = 0; i < 4; ++i) {
        if (pins[i] < 0) {
            continue;
        }
        bool dup = false;
        for (size_t j = 0; j < i; ++j) {
            if (pins[j] == pins[i]) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            keys[key_count] = claw_hw_key_gpio(key_buf[key_count], sizeof(key_buf[key_count]), pins[i]);
            ++key_count;
        }
    }

    esp_err_t err = claw_lua_hw_claim(L, &ud->lease, NULL, keys, key_count);
    if (err == ESP_OK) {
        err = uart_driver_install(ud->port, rx_buf_size, tx_buf_size, 0, NULL, 0);
        ud->installed = err == ESP_OK;
    }
    if (err == ESP_OK) {
        err = uart_param_config(ud->port, &cfg);
    }
    if (err == ESP_OK) {
        err = uart_set_pin(ud->port, tx, rx, rts, cts);
    }
    if (err != ESP_OK) {
        (void)lua_driver_uart_destroy(ud);
        claw_lua_hw_check_err(L, err, "uart.new");
    }
    claw_lua_hw_handle_attach(L, &ud->base);
    return 1;
}

static size_t lua_driver_uart_pop_stash(lua_driver_uart_ud_t *ud, uint8_t *dst, size_t max_len)
{
    if (ud->stash_len == 0 || max_len == 0) {
        return 0;
    }
    size_t n = ud->stash_len < max_len ? ud->stash_len : max_len;
    memcpy(dst, &ud->rx_stash[ud->stash_head], n);
    ud->stash_head += n;
    ud->stash_len -= n;
    if (ud->stash_len == 0) {
        ud->stash_head = 0;
    }
    return n;
}

static int lua_driver_uart_next_byte(lua_State *L, lua_driver_uart_ud_t *ud,
                                     uint32_t timeout_ms, int64_t deadline_us, uint8_t *out_byte)
{
    if (lua_driver_uart_pop_stash(ud, out_byte, 1) == 1) {
        return 1;
    }

    size_t avail = 0;
    if (uart_get_buffered_data_len(ud->port, &avail) == ESP_OK && avail > 0) {
        size_t want = avail < sizeof(ud->rx_stash) ? avail : sizeof(ud->rx_stash);
        int got = uart_read_bytes(ud->port, ud->rx_stash, (uint32_t)want, 0);
        if (got < 0) {
            return -1;
        }
        if (got > 0) {
            ud->stash_head = 0;
            ud->stash_len = (size_t)got;
            return (int)lua_driver_uart_pop_stash(ud, out_byte, 1);
        }
    }

    if (timeout_ms == 0) {
        return uart_read_bytes(ud->port, out_byte, 1, 0);
    }

    for (;;) {
        bool expired = false;
        uint32_t slice_ms = lua_driver_uart_slice_ms(L, deadline_us, &expired);
        if (expired) {
            return 0;
        }
        int got = uart_read_bytes(ud->port, out_byte, 1, lua_driver_uart_ms_to_ticks(slice_ms));
        if (got != 0) {
            return got;
        }
    }
}

static int lua_driver_uart_read(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    lua_Integer len = luaL_checkinteger(L, 2);
    uint32_t timeout_ms = lua_driver_uart_timeout_ms(L, 3, 0);

    if (len <= 0 || len > LUA_DRIVER_UART_MAX_READ_LEN) {
        return luaL_error(L, "uart read length must be 1-%d", LUA_DRIVER_UART_MAX_READ_LEN);
    }

    luaL_Buffer b;
    uint8_t *buf = (uint8_t *)luaL_buffinitsize(L, &b, (size_t)len);
    size_t total = lua_driver_uart_pop_stash(ud, buf, (size_t)len);

    if (total < (size_t)len) {
        if (timeout_ms == 0) {
            int got = uart_read_bytes(ud->port, buf + total, (uint32_t)((size_t)len - total), 0);
            if (got < 0) {
                return luaL_error(L, "uart read failed");
            }
            total += (size_t)got;
        } else {
            int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
            while (total < (size_t)len) {
                bool expired = false;
                uint32_t slice_ms = lua_driver_uart_slice_ms(L, deadline_us, &expired);
                if (expired) {
                    break;
                }
                int got = uart_read_bytes(ud->port, buf + total, (uint32_t)((size_t)len - total),
                                          lua_driver_uart_ms_to_ticks(slice_ms));
                if (got < 0) {
                    return luaL_error(L, "uart read failed");
                }
                total += (size_t)got;
                if (got == 0 && esp_timer_get_time() >= deadline_us) {
                    break;
                }
            }
        }
    }

    luaL_pushresultsize(&b, total);
    return 1;
}

static int lua_driver_uart_read_until_common(lua_State *L, lua_driver_uart_ud_t *ud,
                                             const char *delim, size_t delim_len,
                                             lua_Integer max_len, uint32_t timeout_ms)
{
    int64_t deadline_us = (timeout_ms == 0) ? 0 : esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    uint8_t window[LUA_DRIVER_UART_MAX_DELIM_LEN] = {0};
    size_t win_len = 0;

    for (lua_Integer i = 0; i < max_len; i++) {
        uint8_t byte = 0;
        int got = lua_driver_uart_next_byte(L, ud, timeout_ms, deadline_us, &byte);
        if (got < 0) {
            return luaL_error(L, "uart read failed");
        }
        if (got == 0) {
            break;
        }
        luaL_addchar(&b, (char)byte);
        if (win_len < delim_len) {
            window[win_len++] = byte;
        } else {
            memmove(window, window + 1, delim_len - 1);
            window[delim_len - 1] = byte;
        }
        if (win_len == delim_len && memcmp(window, delim, delim_len) == 0) {
            break;
        }
    }

    luaL_pushresult(&b);
    return 1;
}

static int lua_driver_uart_read_line(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    lua_Integer max_len = luaL_optinteger(L, 2, LUA_DRIVER_UART_MAX_LINE_LEN);
    uint32_t timeout_ms = lua_driver_uart_timeout_ms(L, 3, 0);

    if (max_len <= 0 || max_len > LUA_DRIVER_UART_MAX_LINE_LEN) {
        return luaL_error(L, "uart read_line max_len must be 1-%d", LUA_DRIVER_UART_MAX_LINE_LEN);
    }
    return lua_driver_uart_read_until_common(L, ud, "\n", 1, max_len, timeout_ms);
}

static int lua_driver_uart_read_until(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    size_t delim_len = 0;
    const char *delim = luaL_checklstring(L, 2, &delim_len);
    if (delim_len == 0 || delim_len > LUA_DRIVER_UART_MAX_DELIM_LEN) {
        return luaL_error(L, "uart read_until delim length must be 1-%d", LUA_DRIVER_UART_MAX_DELIM_LEN);
    }
    lua_Integer max_len = luaL_optinteger(L, 3, LUA_DRIVER_UART_MAX_LINE_LEN);
    uint32_t timeout_ms = lua_driver_uart_timeout_ms(L, 4, LUA_DRIVER_UART_DEF_WAIT_MS);
    if (max_len <= 0 || max_len > LUA_DRIVER_UART_MAX_READ_LEN) {
        return luaL_error(L, "uart read_until max_len must be 1-%d", LUA_DRIVER_UART_MAX_READ_LEN);
    }
    return lua_driver_uart_read_until_common(L, ud, delim, delim_len, max_len, timeout_ms);
}

static int lua_driver_uart_write(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    size_t data_len = 0;
    const uint8_t *data = claw_lua_hw_parse_bytes(L, 2, LUA_DRIVER_UART_MAX_READ_LEN, &data_len);

    if (data_len == 0) {
        lua_pushinteger(L, 0);
        return 1;
    }

    int sent = uart_write_bytes(ud->port, (const char *)data, data_len);
    if (sent < 0) {
        return luaL_error(L, "uart write failed");
    }
    lua_pushinteger(L, sent);
    return 1;
}

static int lua_driver_uart_wait_tx_done(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    uint32_t timeout_ms = lua_driver_uart_timeout_ms(L, 2, LUA_DRIVER_UART_DEF_WAIT_MS);

    if (timeout_ms == 0) {
        esp_err_t err = uart_wait_tx_done(ud->port, 0);
        if (err == ESP_ERR_TIMEOUT) {
            lua_pushboolean(L, 0);
            return 1;
        }
        claw_lua_hw_check_err(L, err, "uart wait_tx_done");
        lua_pushboolean(L, 1);
        return 1;
    }

    int64_t deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    for (;;) {
        bool expired = false;
        uint32_t slice_ms = lua_driver_uart_slice_ms(L, deadline_us, &expired);
        if (expired) {
            lua_pushboolean(L, 0);
            return 1;
        }
        esp_err_t err = uart_wait_tx_done(ud->port, lua_driver_uart_ms_to_ticks(slice_ms));
        if (err == ESP_OK) {
            lua_pushboolean(L, 1);
            return 1;
        }
        if (err != ESP_ERR_TIMEOUT) {
            claw_lua_hw_check_err(L, err, "uart wait_tx_done");
        }
    }
}

static int lua_driver_uart_set_baudrate(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    lua_Integer baud = claw_lua_hw_check_int_range(L, 2, 1, INT_MAX, "uart baudrate");
    esp_err_t err = uart_set_baudrate(ud->port, (uint32_t)baud);
    claw_lua_hw_check_err(L, err, "uart set_baudrate");
    ud->baud_rate = (uint32_t)baud;
    return 0;
}

static int lua_driver_uart_available(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    size_t size = 0;
    esp_err_t err = uart_get_buffered_data_len(ud->port, &size);
    claw_lua_hw_check_err(L, err, "uart available");
    lua_pushinteger(L, (lua_Integer)(size + ud->stash_len));
    return 1;
}

static int lua_driver_uart_flush_input(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    ud->stash_head = 0;
    ud->stash_len = 0;
    esp_err_t err = uart_flush_input(ud->port);
    claw_lua_hw_check_err(L, err, "uart flush_input");
    return 0;
}

static int lua_driver_uart_info(lua_State *L)
{
    lua_driver_uart_ud_t *ud = lua_driver_uart_get_ud(L, 1);
    lua_newtable(L);
    lua_pushinteger(L, ud->port);
    lua_setfield(L, -2, "port");
    lua_pushinteger(L, ud->tx_gpio);
    lua_setfield(L, -2, "tx");
    lua_pushinteger(L, ud->rx_gpio);
    lua_setfield(L, -2, "rx");
    lua_pushinteger(L, ud->rts_gpio);
    lua_setfield(L, -2, "rts");
    lua_pushinteger(L, ud->cts_gpio);
    lua_setfield(L, -2, "cts");
    lua_pushinteger(L, (lua_Integer)ud->baud_rate);
    lua_setfield(L, -2, "baud");
    return 1;
}

int luaopen_uart(lua_State *L)
{
    static const luaL_Reg s_methods[] = {
        {"read", lua_driver_uart_read},
        {"read_line", lua_driver_uart_read_line},
        {"read_until", lua_driver_uart_read_until},
        {"write", lua_driver_uart_write},
        {"wait_tx_done", lua_driver_uart_wait_tx_done},
        {"set_baudrate", lua_driver_uart_set_baudrate},
        {"available", lua_driver_uart_available},
        {"flush_input", lua_driver_uart_flush_input},
        {"info", lua_driver_uart_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_lib[] = {
        {"new", lua_driver_uart_new},
        {NULL, NULL}
    };
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_UART_METATABLE, s_methods, NULL);
    luaL_newlib(L, s_lib);
    return 1;
}

esp_err_t lua_driver_uart_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "uart", luaopen_uart, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_driver_uart_desc, "uart", lua_driver_uart_register);
