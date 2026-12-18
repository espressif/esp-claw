/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_driver_rmt.h"

#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_hw.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_rx.h"
#include "driver/rmt_tx.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "lauxlib.h"
#include "soc/soc_caps.h"

#define LUA_DRIVER_RMT_TX_METATABLE "rmt.tx"
#define LUA_DRIVER_RMT_RX_METATABLE "rmt.rx"

#ifdef SOC_RMT_MEM_WORDS_PER_CHANNEL
#define LUA_DRIVER_RMT_DEFAULT_MEM_SYMBOLS SOC_RMT_MEM_WORDS_PER_CHANNEL
#else
#define LUA_DRIVER_RMT_DEFAULT_MEM_SYMBOLS 48
#endif

#define LUA_DRIVER_RMT_DEFAULT_RESOLUTION_HZ       1000000U
#define LUA_DRIVER_RMT_DEFAULT_TX_MEM_SYMBOLS      LUA_DRIVER_RMT_DEFAULT_MEM_SYMBOLS
#define LUA_DRIVER_RMT_DEFAULT_TX_QUEUE_DEPTH      4
#define LUA_DRIVER_RMT_DEFAULT_RX_MEM_SYMBOLS      LUA_DRIVER_RMT_DEFAULT_MEM_SYMBOLS
#define LUA_DRIVER_RMT_DEFAULT_RX_MAX_SYMBOLS      256
#define LUA_DRIVER_RMT_DEFAULT_RX_MIN_NS           1250
#define LUA_DRIVER_RMT_DEFAULT_RX_MAX_NS           32000000
#define LUA_DRIVER_RMT_MAX_SYMBOLS                 4096
#define LUA_DRIVER_RMT_DEFAULT_TX_TIMEOUT_MS       5000

typedef struct {
    claw_lua_hw_handle_t base;
    claw_lua_hw_lease_t lease;
    rmt_channel_handle_t channel;
    rmt_encoder_handle_t encoder;
    rmt_encoder_handle_t bytes_encoder;
    claw_lua_event_queue_handle_t done_queue;
    void *tx_buf;
    int gpio_num;
    uint32_t resolution_hz;
    int mem_block_symbols;
    int trans_queue_depth;
    uint32_t carrier_hz;
    float carrier_duty;
    bool invert_out;
    bool with_dma;
    bool looping;
    bool enabled;
} lua_driver_rmt_tx_ud_t;

typedef struct {
    claw_lua_hw_handle_t base;
    claw_lua_hw_lease_t lease;
    rmt_channel_handle_t channel;
    claw_lua_event_queue_handle_t queue;
    rmt_symbol_word_t *buffer;
    int gpio_num;
    uint32_t resolution_hz;
    int mem_block_symbols;
    int max_symbols;
    uint32_t signal_range_min_ns;
    uint32_t signal_range_max_ns;
    uint32_t carrier_hz;
    float carrier_duty;
    bool invert_in;
    bool with_dma;
    bool enabled;
} lua_driver_rmt_rx_ud_t;

static bool IRAM_ATTR lua_driver_rmt_tx_done_cb(rmt_channel_handle_t channel,
                                                const rmt_tx_done_event_data_t *edata,
                                                void *user_ctx)
{
    (void)channel;
    bool yield = false;
    (void)claw_lua_event_queue_push_from_isr((claw_lua_event_queue_handle_t)user_ctx, edata, &yield);
    return yield;
}

static bool IRAM_ATTR lua_driver_rmt_rx_done_cb(rmt_channel_handle_t channel,
                                                const rmt_rx_done_event_data_t *edata,
                                                void *user_ctx)
{
    (void)channel;
    bool yield = false;
    (void)claw_lua_event_queue_push_from_isr((claw_lua_event_queue_handle_t)user_ctx, edata, &yield);
    return yield;
}

static lua_driver_rmt_tx_ud_t *lua_driver_rmt_tx_get_ud(lua_State *L, int idx)
{
    lua_driver_rmt_tx_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_RMT_TX_METATABLE);
    if (!ud->channel || !ud->enabled) {
        luaL_error(L, "rmt.tx: closed or disabled handle");
    }
    return ud;
}

static lua_driver_rmt_rx_ud_t *lua_driver_rmt_rx_get_ud(lua_State *L, int idx)
{
    lua_driver_rmt_rx_ud_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_RMT_RX_METATABLE);
    if (!ud->channel || !ud->enabled) {
        luaL_error(L, "rmt.rx: closed or disabled handle");
    }
    return ud;
}

static uint32_t lua_driver_rmt_timeout_ms(lua_State *L, int idx, int default_ms)
{
    if (lua_isnoneornil(L, idx)) {
        return (uint32_t)default_ms;
    }
    return (uint32_t)claw_lua_hw_check_int_range(L, idx, 0, INT32_MAX, "rmt timeout");
}

static rmt_symbol_word_t lua_driver_rmt_read_symbol(lua_State *L, int idx, lua_Integer symbol_idx)
{
    rmt_symbol_word_t symbol = { 0 };

    if (!lua_istable(L, idx)) {
        luaL_error(L, "rmt symbol[%d] must be a table", (int)symbol_idx);
    }

    lua_Integer level0 = claw_lua_hw_opt_int_field(L, idx, "level0", 1, 0, 1);
    lua_getfield(L, idx, "duration0");
    lua_Integer duration0 = claw_lua_hw_check_int_range(L, -1, 0, 0x7FFF, "duration0");
    lua_pop(L, 1);

    lua_Integer level1 = claw_lua_hw_opt_int_field(L, idx, "level1", 0, 0, 1);
    lua_getfield(L, idx, "duration1");
    lua_Integer duration1 = claw_lua_hw_check_int_range(L, -1, 0, 0x7FFF, "duration1");
    lua_pop(L, 1);

    symbol.level0 = (uint32_t)level0;
    symbol.duration0 = (uint32_t)duration0;
    symbol.level1 = (uint32_t)level1;
    symbol.duration1 = (uint32_t)duration1;
    return symbol;
}

static int lua_driver_rmt_push_symbols(lua_State *L, const rmt_symbol_word_t *symbols, size_t count)
{
    lua_newtable(L);
    for (size_t i = 0; i < count; i++) {
        lua_newtable(L);
        lua_pushinteger(L, symbols[i].level0 ? 1 : 0);
        lua_setfield(L, -2, "level0");
        lua_pushinteger(L, symbols[i].duration0);
        lua_setfield(L, -2, "duration0");
        lua_pushinteger(L, symbols[i].level1 ? 1 : 0);
        lua_setfield(L, -2, "level1");
        lua_pushinteger(L, symbols[i].duration1);
        lua_setfield(L, -2, "duration1");
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }
    return 1;
}

static esp_err_t lua_driver_rmt_tx_release(void *raw)
{
    lua_driver_rmt_tx_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    ud->looping = false;
    claw_lua_guard_detach(&ud->base.guard);
    esp_err_t first_err = ESP_OK;
    if (ud->enabled && ud->channel) {
        esp_err_t err = rmt_disable(ud->channel);
        if (err != ESP_OK) {
            first_err = err;
        } else {
            ud->enabled = false;
        }
    }
    if (ud->channel) {
        esp_err_t err = rmt_del_channel(ud->channel);
        if (err == ESP_OK) {
            ud->channel = NULL;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    if (ud->encoder) {
        esp_err_t err = rmt_del_encoder(ud->encoder);
        if (err == ESP_OK) {
            ud->encoder = NULL;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    if (ud->bytes_encoder) {
        esp_err_t err = rmt_del_encoder(ud->bytes_encoder);
        if (err == ESP_OK) {
            ud->bytes_encoder = NULL;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    /* Keep done_queue and tx_buf alive if the channel could not be quiesced. */
    if (!ud->enabled || !ud->channel) {
        if (ud->done_queue) {
            claw_lua_event_queue_delete(ud->done_queue);
            ud->done_queue = NULL;
        }
        free(ud->tx_buf);
        ud->tx_buf = NULL;
    }
    if (!ud->channel) {
        esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
        if (first_err == ESP_OK) {
            first_err = rel_err;
        }
    }
    return first_err;
}

static esp_err_t lua_driver_rmt_rx_release(void *raw)
{
    lua_driver_rmt_rx_ud_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);
    esp_err_t first_err = ESP_OK;
    if (ud->enabled && ud->channel) {
        esp_err_t err = rmt_disable(ud->channel);
        if (err != ESP_OK) {
            first_err = err;
        } else {
            ud->enabled = false;
        }
    }
    if (ud->channel) {
        esp_err_t err = rmt_del_channel(ud->channel);
        if (err == ESP_OK) {
            ud->channel = NULL;
        } else if (first_err == ESP_OK) {
            first_err = err;
        }
    }
    /* Keep queue and RX buffer alive if the channel could not be quiesced. */
    if (!ud->enabled || !ud->channel) {
        if (ud->queue) {
            claw_lua_event_queue_delete(ud->queue);
            ud->queue = NULL;
        }
        free(ud->buffer);
        ud->buffer = NULL;
    }
    if (!ud->channel) {
        esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
        if (first_err == ESP_OK) {
            first_err = rel_err;
        }
    }
    return first_err;
}

static void lua_driver_rmt_rx_drain(lua_driver_rmt_rx_ud_t *ud)
{
    rmt_rx_done_event_data_t stale;
    while (ud->queue && claw_lua_event_queue_pop(ud->queue, &stale)) {
    }
}

static void lua_driver_rmt_parse_bytes_encoder(lua_State *L, int idx, rmt_bytes_encoder_config_t *out_cfg)
{
    static const char *const s_be_keys[] = { "bit0", "bit1", "msb_first", NULL };
    luaL_checktype(L, idx, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, idx, s_be_keys, "rmt tx 'bytes_encoder'");

    memset(out_cfg, 0, sizeof(*out_cfg));
    lua_getfield(L, idx, "bit0");
    out_cfg->bit0 = lua_driver_rmt_read_symbol(L, -1, 0);
    lua_pop(L, 1);

    lua_getfield(L, idx, "bit1");
    out_cfg->bit1 = lua_driver_rmt_read_symbol(L, -1, 1);
    lua_pop(L, 1);

    out_cfg->flags.msb_first = claw_lua_hw_opt_bool_field(L, idx, "msb_first", true) ? 1U : 0U;
}

static int lua_driver_rmt_tx_new(lua_State *L)
{
    static const char *const s_tx_opt_keys[] = {
        "gpio",
        "resolution_hz",
        "mem_block_symbols",
        "trans_queue_depth",
        "carrier_hz",
        "carrier_duty",
        "invert_out",
        "with_dma",
        "bytes_encoder",
        NULL
    };

    luaL_checktype(L, 1, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, 1, s_tx_opt_keys, "rmt.tx");

    int gpio_num = (int)claw_lua_hw_opt_int_field(L, 1, "gpio", -1, 0, SOC_GPIO_PIN_COUNT - 1);
    uint32_t resolution_hz = (uint32_t)claw_lua_hw_opt_int_field(
                                 L, 1, "resolution_hz", LUA_DRIVER_RMT_DEFAULT_RESOLUTION_HZ, 1, UINT32_MAX);
    int mem_block_symbols = (int)claw_lua_hw_opt_int_field(
                                L, 1, "mem_block_symbols", LUA_DRIVER_RMT_DEFAULT_TX_MEM_SYMBOLS, 1, INT32_MAX);
    int trans_queue_depth = (int)claw_lua_hw_opt_int_field(
                                L, 1, "trans_queue_depth", LUA_DRIVER_RMT_DEFAULT_TX_QUEUE_DEPTH, 1, INT32_MAX);
    uint32_t carrier_hz = (uint32_t)claw_lua_hw_opt_int_field(L, 1, "carrier_hz", 0, 0, UINT32_MAX);
    float carrier_duty = (float)claw_lua_hw_opt_finite_range(L, 1, "carrier_duty", 0.33, 0.0, 1.0);
    bool invert_out = claw_lua_hw_opt_bool_field(L, 1, "invert_out", false);
    bool with_dma = claw_lua_hw_opt_bool_field(L, 1, "with_dma", false);

    if (gpio_num < 0 || !GPIO_IS_VALID_OUTPUT_GPIO(gpio_num)) {
        return luaL_error(L, "rmt.tx: invalid output gpio");
    }
    if (carrier_hz > 0 && (carrier_duty <= 0.0f || carrier_duty >= 1.0f)) {
        return luaL_error(L, "rmt.tx: carrier_duty must be > 0 and < 1");
    }
#if !SOC_RMT_SUPPORT_DMA
    if (with_dma) {
        return luaL_error(L, "rmt.tx: DMA not supported");
    }
#endif

    bool has_bytes_encoder = false;
    rmt_bytes_encoder_config_t be_cfg = {0};
    lua_getfield(L, 1, "bytes_encoder");
    if (!lua_isnil(L, -1)) {
        has_bytes_encoder = true;
        lua_driver_rmt_parse_bytes_encoder(L, lua_gettop(L), &be_cfg);
    }
    lua_pop(L, 1);

    lua_driver_rmt_tx_ud_t *ud = (lua_driver_rmt_tx_ud_t *)lua_newuserdata(L, sizeof(*ud));
    *ud = (lua_driver_rmt_tx_ud_t) {
        .gpio_num = gpio_num,
        .resolution_hz = resolution_hz,
        .mem_block_symbols = mem_block_symbols,
        .trans_queue_depth = trans_queue_depth,
        .carrier_hz = carrier_hz,
        .carrier_duty = carrier_duty,
        .invert_out = invert_out,
        .with_dma = with_dma,
    };

    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_RMT_TX_METATABLE, lua_driver_rmt_tx_release);
    esp_err_t err = claw_lua_hw_claim_gpio(L, &ud->lease, NULL, gpio_num);
    if (err == ESP_OK) {
        rmt_tx_channel_config_t tx_cfg = {
            .clk_src = RMT_CLK_SRC_DEFAULT,
            .resolution_hz = resolution_hz,
            .mem_block_symbols = mem_block_symbols,
            .trans_queue_depth = trans_queue_depth,
            .gpio_num = gpio_num,
            .flags = { .invert_out = invert_out ? 1U : 0U, .with_dma = with_dma ? 1U : 0U },
        };
        err = rmt_new_tx_channel(&tx_cfg, &ud->channel);
    }
    if (err == ESP_OK) {
        const claw_lua_event_queue_config_t qcfg = {
            .capacity = 1,
            .item_size = sizeof(rmt_tx_done_event_data_t),
            .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
            .kind = "rmt.tx.queue",
        };
        /* Pass NULL so ud->base.guard owns stopping the TX channel before deleting done_queue. */
        err = claw_lua_event_queue_create(NULL, &qcfg, &ud->done_queue);
    }
    if (err == ESP_OK) {
        claw_lua_hw_handle_attach(L, &ud->base);
        rmt_tx_event_callbacks_t tx_cbs = { .on_trans_done = lua_driver_rmt_tx_done_cb };
        err = rmt_tx_register_event_callbacks(ud->channel, &tx_cbs, ud->done_queue);
    }
    if (err == ESP_OK && carrier_hz > 0) {
        rmt_carrier_config_t carrier_cfg = { .frequency_hz = carrier_hz, .duty_cycle = carrier_duty };
        err = rmt_apply_carrier(ud->channel, &carrier_cfg);
    }
    if (err == ESP_OK) {
        rmt_copy_encoder_config_t encoder_cfg = {};
        err = rmt_new_copy_encoder(&encoder_cfg, &ud->encoder);
    }
    if (err == ESP_OK && has_bytes_encoder) {
        err = rmt_new_bytes_encoder(&be_cfg, &ud->bytes_encoder);
    }
    if (err == ESP_OK) {
        err = rmt_enable(ud->channel);
        ud->enabled = (err == ESP_OK);
    }
    if (err != ESP_OK) {
        (void)lua_driver_rmt_tx_release(ud);
        claw_lua_hw_check_err(L, err, "rmt.tx");
    }
    return 1;
}

static int lua_driver_rmt_rx_new(lua_State *L)
{
    static const char *const s_rx_opt_keys[] = {
        "gpio",
        "resolution_hz",
        "mem_block_symbols",
        "max_symbols",
        "signal_range_min_ns",
        "signal_range_max_ns",
        "invert_in",
        "with_dma",
        "carrier_hz",
        "carrier_duty",
        NULL
    };

    luaL_checktype(L, 1, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, 1, s_rx_opt_keys, "rmt.rx");

    int gpio_num = (int)claw_lua_hw_opt_int_field(L, 1, "gpio", -1, 0, SOC_GPIO_PIN_COUNT - 1);
    uint32_t resolution_hz = (uint32_t)claw_lua_hw_opt_int_field(
                                 L, 1, "resolution_hz", LUA_DRIVER_RMT_DEFAULT_RESOLUTION_HZ, 1, UINT32_MAX);
    int mem_block_symbols = (int)claw_lua_hw_opt_int_field(
                                L, 1, "mem_block_symbols", LUA_DRIVER_RMT_DEFAULT_RX_MEM_SYMBOLS, 1, INT32_MAX);
    int max_symbols = (int)claw_lua_hw_opt_int_field(
                          L, 1, "max_symbols", LUA_DRIVER_RMT_DEFAULT_RX_MAX_SYMBOLS, 1, LUA_DRIVER_RMT_MAX_SYMBOLS);
    uint32_t min_ns = (uint32_t)claw_lua_hw_opt_int_field(
                          L, 1, "signal_range_min_ns", LUA_DRIVER_RMT_DEFAULT_RX_MIN_NS, 0, UINT32_MAX);
    uint32_t max_ns = (uint32_t)claw_lua_hw_opt_int_field(
                          L, 1, "signal_range_max_ns", LUA_DRIVER_RMT_DEFAULT_RX_MAX_NS, 0, UINT32_MAX);
    bool invert_in = claw_lua_hw_opt_bool_field(L, 1, "invert_in", false);
    bool with_dma = claw_lua_hw_opt_bool_field(L, 1, "with_dma", false);
    uint32_t carrier_hz = (uint32_t)claw_lua_hw_opt_int_field(L, 1, "carrier_hz", 0, 0, UINT32_MAX);
    float carrier_duty = (float)claw_lua_hw_opt_finite_range(L, 1, "carrier_duty", 0.33, 0.0, 1.0);

    if (gpio_num < 0 || !GPIO_IS_VALID_GPIO(gpio_num)) {
        return luaL_error(L, "rmt.rx: invalid gpio");
    }
    if (min_ns >= max_ns) {
        return luaL_error(L, "rmt.rx: signal_range_min_ns must be < signal_range_max_ns");
    }
    if (carrier_hz > 0 && (carrier_duty <= 0.0f || carrier_duty >= 1.0f)) {
        return luaL_error(L, "rmt.rx: carrier_duty must be > 0 and < 1");
    }
#if !SOC_RMT_SUPPORT_DMA
    if (with_dma) {
        return luaL_error(L, "rmt.rx: DMA not supported");
    }
#endif

    lua_driver_rmt_rx_ud_t *ud = (lua_driver_rmt_rx_ud_t *)lua_newuserdata(L, sizeof(*ud));
    *ud = (lua_driver_rmt_rx_ud_t) {
        .gpio_num = gpio_num,
        .resolution_hz = resolution_hz,
        .mem_block_symbols = mem_block_symbols,
        .max_symbols = max_symbols,
        .signal_range_min_ns = min_ns,
        .signal_range_max_ns = max_ns,
        .carrier_hz = carrier_hz,
        .carrier_duty = carrier_duty,
        .invert_in = invert_in,
        .with_dma = with_dma,
    };

    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_RMT_RX_METATABLE, lua_driver_rmt_rx_release);
    esp_err_t err = claw_lua_hw_claim_gpio(L, &ud->lease, NULL, gpio_num);
    if (err == ESP_OK) {
        rmt_rx_channel_config_t rx_cfg = {
            .clk_src = RMT_CLK_SRC_DEFAULT,
            .resolution_hz = resolution_hz,
            .mem_block_symbols = mem_block_symbols,
            .gpio_num = gpio_num,
            .flags = { .invert_in = invert_in ? 1U : 0U, .with_dma = with_dma ? 1U : 0U },
        };
        err = rmt_new_rx_channel(&rx_cfg, &ud->channel);
    }
    if (err == ESP_OK) {
        const claw_lua_event_queue_config_t qcfg = {
            .capacity = 1,
            .item_size = sizeof(rmt_rx_done_event_data_t),
            .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
            .kind = "rmt.rx.queue",
        };
        /* Pass NULL so ud->base.guard owns stopping the ISR before deleting queue. */
        err = claw_lua_event_queue_create(NULL, &qcfg, &ud->queue);
    }
    if (err == ESP_OK) {
        claw_lua_hw_handle_attach(L, &ud->base);
        rmt_rx_event_callbacks_t cbs = { .on_recv_done = lua_driver_rmt_rx_done_cb };
        err = rmt_rx_register_event_callbacks(ud->channel, &cbs, ud->queue);
    }
    if (err == ESP_OK && carrier_hz > 0) {
        rmt_carrier_config_t carrier_cfg = { .frequency_hz = carrier_hz, .duty_cycle = carrier_duty };
        err = rmt_apply_carrier(ud->channel, &carrier_cfg);
    }
    if (err == ESP_OK) {
        ud->buffer = calloc((size_t)max_symbols, sizeof(rmt_symbol_word_t));
        if (!ud->buffer) {
            err = ESP_ERR_NO_MEM;
        }
    }
    if (err == ESP_OK) {
        err = rmt_enable(ud->channel);
        ud->enabled = (err == ESP_OK);
    }
    if (err != ESP_OK) {
        (void)lua_driver_rmt_rx_release(ud);
        claw_lua_hw_check_err(L, err, "rmt.rx");
    }
    lua_driver_rmt_rx_drain(ud);
    return 1;
}

static void lua_driver_rmt_parse_tx_opts(lua_State *L, int idx, int *loop_count, uint32_t *eot_level)
{
    static const char *const s_tx_send_keys[] = { "loop_count", "eot_level", NULL };
    *loop_count = 0;
    *eot_level = 0;
    if (lua_isnoneornil(L, idx)) {
        return;
    }
    luaL_checktype(L, idx, LUA_TTABLE);
    claw_lua_hw_check_table_keys(L, idx, s_tx_send_keys, "rmt tx opts");

    *loop_count = (int)claw_lua_hw_opt_int_field(L, idx, "loop_count", 0, -1, INT32_MAX);
    *eot_level = (uint32_t)claw_lua_hw_opt_int_field(L, idx, "eot_level", 0, 0, 1);
}

static int lua_driver_rmt_tx_submit(lua_State *L, lua_driver_rmt_tx_ud_t *ud,
                                    rmt_encoder_handle_t encoder, void *heap_buf, size_t bytes,
                                    uint32_t timeout_ms, int loop_count, uint32_t eot_level)
{
    rmt_tx_done_event_data_t stale;
    while (ud->done_queue && claw_lua_event_queue_pop(ud->done_queue, &stale)) {
    }

    ud->tx_buf = heap_buf;
    rmt_transmit_config_t tx_cfg = {
        .loop_count = loop_count,
        .flags.eot_level = eot_level ? 1U : 0U,
    };
    esp_err_t err = rmt_transmit(ud->channel, encoder, heap_buf, bytes, &tx_cfg);
    if (err != ESP_OK) {
        free(ud->tx_buf);
        ud->tx_buf = NULL;
        return luaL_error(L, "rmt tx: rmt_transmit failed: %s", esp_err_to_name(err));
    }

    if (loop_count == -1) {
        ud->looping = true;
        lua_pushboolean(L, 1);
        return 1;
    }

    rmt_tx_done_event_data_t evt;
    claw_lua_wait_result_t wait_res = CLAW_LUA_WAIT_READY;
    if (!claw_lua_event_queue_pop(ud->done_queue, &evt)) {
        claw_lua_wait_source_t src = claw_lua_event_queue_source(ud->done_queue);
        wait_res = claw_lua_wait_one_try(L, &src, timeout_ms);
        if (wait_res == CLAW_LUA_WAIT_READY && !claw_lua_event_queue_pop(ud->done_queue, &evt)) {
            wait_res = CLAW_LUA_WAIT_TIMEOUT;
        }
    }

    if (wait_res != CLAW_LUA_WAIT_READY) {
        /* Disable channel before freeing ud->tx_buf so DMA/ISR cannot read freed memory. */
        esp_err_t stop_err = rmt_disable(ud->channel);
        if (stop_err == ESP_OK) {
            ud->enabled = false;
            free(ud->tx_buf);
            ud->tx_buf = NULL;
            if (rmt_enable(ud->channel) == ESP_OK) {
                ud->enabled = true;
            }
        }
        if (wait_res == CLAW_LUA_WAIT_STOPPED) {
            claw_lua_runtime_check_interrupt(L);
        }
        return luaL_error(L, "rmt tx: wait failed: %s", esp_err_to_name(ESP_ERR_TIMEOUT));
    }

    free(ud->tx_buf);
    ud->tx_buf = NULL;
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_driver_rmt_tx_send(lua_State *L)
{
    lua_driver_rmt_tx_ud_t *ud = lua_driver_rmt_tx_get_ud(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    uint32_t timeout_ms = (uint32_t)lua_driver_rmt_timeout_ms(
                              L, 3, LUA_DRIVER_RMT_DEFAULT_TX_TIMEOUT_MS);
    int loop_count = 0;
    uint32_t eot_level = 0;
    lua_driver_rmt_parse_tx_opts(L, 4, &loop_count, &eot_level);

    lua_Integer count = luaL_len(L, 2);
    if (count <= 0 || count > LUA_DRIVER_RMT_MAX_SYMBOLS) {
        return luaL_error(L, "rmt tx: symbol count must be 1-%d", LUA_DRIVER_RMT_MAX_SYMBOLS);
    }
    if (ud->looping || ud->tx_buf) {
        return luaL_error(L, "rmt tx: transfer active; call stop() or close() first");
    }

    /* Parse into a Lua-managed scratch buffer first so invalid symbols never leak C heap or brick ud->tx_buf. */
    size_t bytes = (size_t)count * sizeof(rmt_symbol_word_t);
    rmt_symbol_word_t *parsed = (rmt_symbol_word_t *)lua_newuserdata(L, bytes);
    for (lua_Integer i = 0; i < count; i++) {
        lua_rawgeti(L, 2, i + 1);
        parsed[i] = lua_driver_rmt_read_symbol(L, -1, i + 1);
        lua_pop(L, 1);
    }

    void *symbols = malloc(bytes);
    if (!symbols) {
        return luaL_error(L, "rmt tx: out of memory");
    }
    memcpy(symbols, parsed, bytes);
    lua_pop(L, 1);

    return lua_driver_rmt_tx_submit(L, ud, ud->encoder, symbols, bytes, timeout_ms, loop_count, eot_level);
}

static int lua_driver_rmt_tx_send_raw(lua_State *L)
{
    lua_driver_rmt_tx_ud_t *ud = lua_driver_rmt_tx_get_ud(L, 1);
    size_t bytes = 0;
    const char *raw = luaL_checklstring(L, 2, &bytes);
    uint32_t timeout_ms = (uint32_t)lua_driver_rmt_timeout_ms(
                              L, 3, LUA_DRIVER_RMT_DEFAULT_TX_TIMEOUT_MS);
    int loop_count = 0;
    uint32_t eot_level = 0;
    lua_driver_rmt_parse_tx_opts(L, 4, &loop_count, &eot_level);

    if (bytes == 0 || (bytes % sizeof(rmt_symbol_word_t)) != 0 ||
            (bytes / sizeof(rmt_symbol_word_t)) > LUA_DRIVER_RMT_MAX_SYMBOLS) {
        return luaL_error(L, "rmt send_raw byte length must be a 4-byte multiple (1-%d symbols)",
                          LUA_DRIVER_RMT_MAX_SYMBOLS);
    }
    if (ud->looping || ud->tx_buf) {
        return luaL_error(L, "rmt tx: transfer active; call stop() or close() first");
    }

    void *symbols = malloc(bytes);
    if (!symbols) {
        return luaL_error(L, "rmt tx: out of memory");
    }
    memcpy(symbols, raw, bytes);
    return lua_driver_rmt_tx_submit(L, ud, ud->encoder, symbols, bytes, timeout_ms, loop_count, eot_level);
}

static int lua_driver_rmt_tx_send_bytes(lua_State *L)
{
    lua_driver_rmt_tx_ud_t *ud = lua_driver_rmt_tx_get_ud(L, 1);
    if (!ud->bytes_encoder) {
        return luaL_error(L, "rmt send_bytes: bytes_encoder was not configured in rmt.tx()");
    }
    size_t bytes = 0;
    const char *data = luaL_checklstring(L, 2, &bytes);
    uint32_t timeout_ms = (uint32_t)lua_driver_rmt_timeout_ms(
                              L, 3, LUA_DRIVER_RMT_DEFAULT_TX_TIMEOUT_MS);
    int loop_count = 0;
    uint32_t eot_level = 0;
    lua_driver_rmt_parse_tx_opts(L, 4, &loop_count, &eot_level);

    if (bytes == 0 || bytes > LUA_DRIVER_RMT_MAX_SYMBOLS) {
        return luaL_error(L, "rmt send_bytes length must be 1-%d bytes", LUA_DRIVER_RMT_MAX_SYMBOLS);
    }
    if (ud->looping || ud->tx_buf) {
        return luaL_error(L, "rmt tx: transfer active; call stop() or close() first");
    }

    void *copy = malloc(bytes);
    if (!copy) {
        return luaL_error(L, "rmt tx: out of memory");
    }
    memcpy(copy, data, bytes);
    return lua_driver_rmt_tx_submit(L, ud, ud->bytes_encoder, copy, bytes, timeout_ms, loop_count, eot_level);
}

static int lua_driver_rmt_tx_stop(lua_State *L)
{
    lua_driver_rmt_tx_ud_t *ud = lua_driver_rmt_tx_get_ud(L, 1);
    if (ud->enabled) {
        esp_err_t err = rmt_disable(ud->channel);
        if (err != ESP_OK) {
            return luaL_error(L, "rmt tx stop failed: %s", esp_err_to_name(err));
        }
        ud->enabled = false;
    }
    free(ud->tx_buf);
    ud->tx_buf = NULL;
    ud->looping = false;
    rmt_tx_done_event_data_t stale;
    while (ud->done_queue && claw_lua_event_queue_pop(ud->done_queue, &stale)) {
    }
    esp_err_t err = rmt_enable(ud->channel);
    if (err != ESP_OK) {
        return luaL_error(L, "rmt tx re-enable failed: %s", esp_err_to_name(err));
    }
    ud->enabled = true;
    return 0;
}

static claw_lua_wait_result_t lua_driver_rmt_rx_wait(lua_State *L, lua_driver_rmt_rx_ud_t *ud,
                                                     uint32_t timeout_ms, rmt_rx_done_event_data_t *evt)
{
    if (claw_lua_event_queue_pop(ud->queue, evt)) {
        return CLAW_LUA_WAIT_READY;
    }
    if (timeout_ms == 0) {
        return claw_lua_runtime_stop_requested(L) ? CLAW_LUA_WAIT_STOPPED : CLAW_LUA_WAIT_TIMEOUT;
    }
    claw_lua_wait_source_t src = claw_lua_event_queue_source(ud->queue);
    claw_lua_wait_result_t res = claw_lua_wait_one_try(L, &src, timeout_ms);
    if (res != CLAW_LUA_WAIT_READY) {
        return res;
    }
    return claw_lua_event_queue_pop(ud->queue, evt) ? CLAW_LUA_WAIT_READY : CLAW_LUA_WAIT_TIMEOUT;
}

static void lua_driver_rmt_rx_reset_fsm(lua_driver_rmt_rx_ud_t *ud)
{
    if (ud->enabled && ud->channel) {
        if (rmt_disable(ud->channel) == ESP_OK) {
            ud->enabled = false;
            lua_driver_rmt_rx_drain(ud);
            if (rmt_enable(ud->channel) == ESP_OK) {
                ud->enabled = true;
            }
        }
    }
}

static int lua_driver_rmt_rx_push_result(lua_State *L, const rmt_rx_done_event_data_t *evt, bool raw)
{
    if (raw) {
        lua_pushlstring(L, (const char *)evt->received_symbols,
                        evt->num_symbols * sizeof(rmt_symbol_word_t));
        return 1;
    }
    return lua_driver_rmt_push_symbols(L, evt->received_symbols, evt->num_symbols);
}

static int lua_driver_rmt_rx_receive_common(lua_State *L, bool raw)
{
    lua_driver_rmt_rx_ud_t *ud = lua_driver_rmt_rx_get_ud(L, 1);
    uint32_t timeout_ms = (uint32_t)lua_driver_rmt_timeout_ms(L, 2, 1000);

    rmt_receive_config_t rcv_cfg = {
        .signal_range_min_ns = ud->signal_range_min_ns,
        .signal_range_max_ns = ud->signal_range_max_ns,
    };
    lua_driver_rmt_rx_drain(ud);
    esp_err_t err = rmt_receive(ud->channel, ud->buffer,
                                (size_t)ud->max_symbols * sizeof(rmt_symbol_word_t),
                                &rcv_cfg);
    if (err != ESP_OK) {
        return luaL_error(L, "rmt rx: rmt_receive failed: %s", esp_err_to_name(err));
    }

    rmt_rx_done_event_data_t evt;
    claw_lua_wait_result_t res = lua_driver_rmt_rx_wait(L, ud, timeout_ms, &evt);
    if (res != CLAW_LUA_WAIT_READY) {
        lua_driver_rmt_rx_reset_fsm(ud);
        if (res == CLAW_LUA_WAIT_STOPPED) {
            claw_lua_runtime_check_interrupt(L);
        }
        lua_pushnil(L);
        lua_pushstring(L, "timeout");
        return 2;
    }

    return lua_driver_rmt_rx_push_result(L, &evt, raw);
}

static int lua_driver_rmt_rx_receive(lua_State *L)
{
    return lua_driver_rmt_rx_receive_common(L, false);
}

static int lua_driver_rmt_rx_receive_raw(lua_State *L)
{
    return lua_driver_rmt_rx_receive_common(L, true);
}

static int lua_driver_rmt_rx_start(lua_State *L)
{
    lua_driver_rmt_rx_ud_t *ud = lua_driver_rmt_rx_get_ud(L, 1);

    rmt_receive_config_t rcv_cfg = {
        .signal_range_min_ns = ud->signal_range_min_ns,
        .signal_range_max_ns = ud->signal_range_max_ns,
    };
    lua_driver_rmt_rx_drain(ud);
    esp_err_t err = rmt_receive(ud->channel, ud->buffer,
                                (size_t)ud->max_symbols * sizeof(rmt_symbol_word_t),
                                &rcv_cfg);
    if (err != ESP_OK) {
        return luaL_error(L, "rmt rx: rmt_receive failed: %s", esp_err_to_name(err));
    }

    lua_pushboolean(L, 1);
    return 1;
}

static int lua_driver_rmt_rx_stop(lua_State *L)
{
    lua_driver_rmt_rx_ud_t *ud = lua_driver_rmt_rx_get_ud(L, 1);
    lua_driver_rmt_rx_reset_fsm(ud);
    if (!ud->enabled) {
        return luaL_error(L, "rmt rx stop failed");
    }
    return 0;
}

static int lua_driver_rmt_rx_read_common(lua_State *L, bool raw)
{
    lua_driver_rmt_rx_ud_t *ud = lua_driver_rmt_rx_get_ud(L, 1);
    uint32_t timeout_ms = (uint32_t)lua_driver_rmt_timeout_ms(L, 2, 1000);

    rmt_rx_done_event_data_t evt;
    claw_lua_wait_result_t res = lua_driver_rmt_rx_wait(L, ud, timeout_ms, &evt);
    if (res != CLAW_LUA_WAIT_READY) {
        if (res == CLAW_LUA_WAIT_STOPPED) {
            claw_lua_runtime_check_interrupt(L);
        }
        lua_pushnil(L);
        lua_pushstring(L, "timeout");
        return 2;
    }

    return lua_driver_rmt_rx_push_result(L, &evt, raw);
}

static int lua_driver_rmt_rx_read(lua_State *L)
{
    return lua_driver_rmt_rx_read_common(L, false);
}

static int lua_driver_rmt_rx_read_raw(lua_State *L)
{
    return lua_driver_rmt_rx_read_common(L, true);
}

static int lua_driver_rmt_tx_info(lua_State *L)
{
    lua_driver_rmt_tx_ud_t *ud = lua_driver_rmt_tx_get_ud(L, 1);
    lua_newtable(L);
    lua_pushstring(L, "tx");
    lua_setfield(L, -2, "mode");
    lua_pushinteger(L, ud->gpio_num);
    lua_setfield(L, -2, "gpio");
    lua_pushinteger(L, ud->resolution_hz);
    lua_setfield(L, -2, "resolution_hz");
    lua_pushinteger(L, ud->mem_block_symbols);
    lua_setfield(L, -2, "mem_block_symbols");
    lua_pushinteger(L, ud->trans_queue_depth);
    lua_setfield(L, -2, "trans_queue_depth");
    lua_pushinteger(L, ud->carrier_hz);
    lua_setfield(L, -2, "carrier_hz");
    lua_pushnumber(L, ud->carrier_duty);
    lua_setfield(L, -2, "carrier_duty");
    lua_pushboolean(L, ud->invert_out);
    lua_setfield(L, -2, "invert_out");
    lua_pushboolean(L, ud->with_dma);
    lua_setfield(L, -2, "with_dma");
    lua_pushboolean(L, ud->bytes_encoder != NULL);
    lua_setfield(L, -2, "has_bytes_encoder");
    return 1;
}

static int lua_driver_rmt_rx_info(lua_State *L)
{
    lua_driver_rmt_rx_ud_t *ud = lua_driver_rmt_rx_get_ud(L, 1);
    lua_newtable(L);
    lua_pushstring(L, "rx");
    lua_setfield(L, -2, "mode");
    lua_pushinteger(L, ud->gpio_num);
    lua_setfield(L, -2, "gpio");
    lua_pushinteger(L, ud->resolution_hz);
    lua_setfield(L, -2, "resolution_hz");
    lua_pushinteger(L, ud->mem_block_symbols);
    lua_setfield(L, -2, "mem_block_symbols");
    lua_pushinteger(L, ud->max_symbols);
    lua_setfield(L, -2, "max_symbols");
    lua_pushinteger(L, ud->signal_range_min_ns);
    lua_setfield(L, -2, "signal_range_min_ns");
    lua_pushinteger(L, ud->signal_range_max_ns);
    lua_setfield(L, -2, "signal_range_max_ns");
    lua_pushinteger(L, ud->carrier_hz);
    lua_setfield(L, -2, "carrier_hz");
    lua_pushboolean(L, ud->invert_in);
    lua_setfield(L, -2, "invert_in");
    lua_pushboolean(L, ud->with_dma);
    lua_setfield(L, -2, "with_dma");
    return 1;
}

static bool lua_driver_rmt_rx_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_driver_rmt_rx_ud_t *ud =
        (lua_driver_rmt_rx_ud_t *)luaL_testudata(L, index, LUA_DRIVER_RMT_RX_METATABLE);
    if (!ud || !ud->channel || !ud->enabled || ud->base.closing || !ud->queue) {
        return false;
    }
    *out = claw_lua_event_queue_source(ud->queue);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_rmt_rx_wait_adapter = {
    .get_source = lua_driver_rmt_rx_get_source,
};

int luaopen_rmt(lua_State *L)
{
    static const luaL_Reg s_tx_methods[] = {
        {"send", lua_driver_rmt_tx_send},
        {"send_raw", lua_driver_rmt_tx_send_raw},
        {"send_bytes", lua_driver_rmt_tx_send_bytes},
        {"stop", lua_driver_rmt_tx_stop},
        {"info", lua_driver_rmt_tx_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_rx_methods[] = {
        {"receive", lua_driver_rmt_rx_receive},
        {"receive_raw", lua_driver_rmt_rx_receive_raw},
        {"start", lua_driver_rmt_rx_start},
        {"stop", lua_driver_rmt_rx_stop},
        {"read", lua_driver_rmt_rx_read},
        {"read_raw", lua_driver_rmt_rx_read_raw},
        {"info", lua_driver_rmt_rx_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_lib[] = {
        {"tx", lua_driver_rmt_tx_new},
        {"rx", lua_driver_rmt_rx_new},
        {NULL, NULL}
    };
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_RMT_TX_METATABLE, s_tx_methods, NULL);
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_RMT_RX_METATABLE, s_rx_methods, &s_rmt_rx_wait_adapter);
    luaL_newlib(L, s_lib);
    return 1;
}

esp_err_t lua_driver_rmt_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "rmt", luaopen_rmt, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_driver_rmt_desc, "rmt", lua_driver_rmt_register);
