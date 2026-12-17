/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_driver_gpio.h"

#include <limits.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "claw_lua_hw.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lauxlib.h"
#include "soc/soc_caps.h"

#define LUA_DRIVER_GPIO_LEGACY_MT        "gpio.pin"
#define LUA_DRIVER_GPIO_HANDLE_MT        "gpio.handle"
#define LUA_DRIVER_GPIO_DEF_QUEUE_SIZE   16
#define LUA_DRIVER_GPIO_MAX_QUEUE_SIZE   128

typedef struct {
    claw_lua_hw_lease_t lease;
    claw_lua_guard_t guard;
    int pin;
} lua_gpio_t;

typedef struct {
    int level;
    int64_t timestamp_us;
} lua_gpio_event_t;

typedef struct {
    claw_lua_hw_handle_t base;
    claw_lua_hw_lease_t lease;
    claw_lua_event_queue_handle_t queue;
    int pin;
    gpio_mode_t mode;
    gpio_pull_mode_t pull;
    gpio_int_type_t intr;
    int mode_idx;
    int pull_idx;
    int intr_idx;
    int last_level;
    atomic_bool intr_disarmed;
    bool isr_attached;
} lua_gpio_handle_t;

static const char *TAG = "lua_gpio";
static const char s_gpio_key;

static const char *const s_mode_names[] = {
    "input",
    "output",
    "input_output",
    "output_od",
    "input_output_od",
    "disable",
    NULL
};

static const gpio_mode_t s_modes[] = {
    GPIO_MODE_INPUT,
    GPIO_MODE_OUTPUT,
    GPIO_MODE_INPUT_OUTPUT,
    GPIO_MODE_OUTPUT_OD,
    GPIO_MODE_INPUT_OUTPUT_OD,
    GPIO_MODE_DISABLE,
};

static const char *const s_pull_names[] = {
    "none",
    "up",
    "down",
    "updown",
    NULL
};

static const gpio_pull_mode_t s_pulls[] = {
    GPIO_FLOATING,
    GPIO_PULLUP_ONLY,
    GPIO_PULLDOWN_ONLY,
    GPIO_PULLUP_PULLDOWN,
};

static const char *const s_intr_names[] = {
    "none",
    "posedge",
    "negedge",
    "anyedge",
    "low",
    "high",
    NULL
};

static const gpio_int_type_t s_intr_types[] = {
    GPIO_INTR_DISABLE,
    GPIO_INTR_POSEDGE,
    GPIO_INTR_NEGEDGE,
    GPIO_INTR_ANYEDGE,
    GPIO_INTR_LOW_LEVEL,
    GPIO_INTR_HIGH_LEVEL,
};

static const char *const s_drive_names[] = {
    "5ma",
    "10ma",
    "20ma",
    "40ma",
    NULL
};

static const gpio_drive_cap_t s_drives[] = {
    GPIO_DRIVE_CAP_0,
    GPIO_DRIVE_CAP_1,
    GPIO_DRIVE_CAP_2,
    GPIO_DRIVE_CAP_3,
};

static const char *const s_gpio_opt_keys[] = {
    "mode",
    "pull",
    "level",
    "drive",
    "intr",
    "queue_size",
    NULL
};

static esp_err_t lua_gpio_close(lua_gpio_t *gpio)
{
    if (!gpio) {
        return ESP_OK;
    }
    claw_lua_guard_detach(&gpio->guard);
    if (!gpio->lease.id) {
        return ESP_OK;
    }
    esp_err_t reset_err = gpio_reset_pin(gpio->pin);
    esp_err_t rel_err = claw_lua_hw_release(&gpio->lease);
    return reset_err != ESP_OK ? reset_err : rel_err;
}

static void lua_gpio_guard_release(claw_lua_guard_t *guard)
{
    lua_gpio_t *gpio = (lua_gpio_t *)((char *)guard - offsetof(lua_gpio_t, guard));
    esp_err_t err = lua_gpio_close(gpio);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Guard cleanup failed: %s", esp_err_to_name(err));
    }
}

static int lua_gpio_gc(lua_State *L)
{
    lua_gpio_t *gpio = (lua_gpio_t *)luaL_testudata(L, 1, LUA_DRIVER_GPIO_LEGACY_MT);
    if (gpio) {
        esp_err_t err = lua_gpio_close(gpio);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Cleanup failed: %s", esp_err_to_name(err));
        }
    }
    return 0;
}

static int lua_gpio_check_pin(lua_State *L, int idx, bool need_output)
{
    lua_Integer pin = luaL_checkinteger(L, idx);
    luaL_argcheck(L, pin >= 0 && pin < SOC_GPIO_PIN_COUNT && GPIO_IS_VALID_GPIO((int)pin) &&
                  (!need_output || GPIO_IS_VALID_OUTPUT_GPIO((int)pin)),
                  idx, need_output ? "invalid output GPIO" : "invalid GPIO");
    return (int)pin;
}

static lua_gpio_t *lua_gpio_claim(lua_State *L, int pin, bool *out_newly_claimed)
{
    if (out_newly_claimed) {
        *out_newly_claimed = false;
    }
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_gpio_key);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &s_gpio_key);
    }
    lua_rawgeti(L, -1, pin);
    lua_gpio_t *gpio = lua_touserdata(L, -1);
    if (!gpio || !gpio->lease.id) {
        if (!gpio) {
            lua_pop(L, 1);
            /* Allocate and root the Lua object before claiming hardware so OOM cannot leak a lease. */
            gpio = lua_newuserdata(L, sizeof(*gpio));
            *gpio = (lua_gpio_t) {
                .pin = pin
            };
            luaL_setmetatable(L, LUA_DRIVER_GPIO_LEGACY_MT);
            lua_pushvalue(L, -1);
            lua_rawseti(L, -3, pin);
        }
        esp_err_t err = claw_lua_hw_claim_gpio(L, &gpio->lease, NULL, pin);
        if (err != ESP_OK) {
            lua_pop(L, 2);
            claw_lua_hw_check_err(L, err, "gpio claim");
        }
        /* Switch IO_MUX back to GPIO before applying direction/level on pins with non-GPIO defaults. */
        err = gpio_reset_pin(pin);
        if (err != ESP_OK) {
            (void)claw_lua_hw_release(&gpio->lease);
            lua_pop(L, 2);
            claw_lua_hw_check_err(L, err, "gpio reset");
        }
        claw_lua_guard_attach(L, &gpio->guard, LUA_DRIVER_GPIO_LEGACY_MT, lua_gpio_guard_release);
        if (out_newly_claimed) {
            *out_newly_claimed = true;
        }
    }
    lua_pop(L, 2);
    return gpio;
}

static void lua_gpio_rollback_claim(lua_gpio_t *gpio, bool newly_claimed)
{
    if (newly_claimed && gpio) {
        (void)lua_gpio_close(gpio);
    }
}

static int lua_driver_gpio_close(lua_State *L)
{
    int pin = lua_gpio_check_pin(L, 1, false);
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_gpio_key);
    if (lua_istable(L, -1)) {
        lua_rawgeti(L, -1, pin);
        lua_gpio_t *gpio = lua_touserdata(L, -1);
        esp_err_t err = gpio ? lua_gpio_close(gpio) : ESP_OK;
        if (err != ESP_OK) {
            return luaL_error(L, "gpio close failed: %s", esp_err_to_name(err));
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return 0;
}

static int lua_driver_gpio_set_direction(lua_State *L)
{
    int opt = luaL_checkoption(L, 2, NULL, s_mode_names);
    gpio_mode_t mode = s_modes[opt];
    bool need_output = (mode & GPIO_MODE_DEF_OUTPUT) != 0;
    int pin = lua_gpio_check_pin(L, 1, need_output);

    bool newly_claimed = false;
    lua_gpio_t *gpio = lua_gpio_claim(L, pin, &newly_claimed);
    esp_err_t err = gpio_set_direction(pin, mode);
    if (err != ESP_OK) {
        lua_gpio_rollback_claim(gpio, newly_claimed);
        claw_lua_hw_check_err(L, err, "gpio_set_direction");
    }

    return 0;
}

static int lua_driver_gpio_set_level(lua_State *L)
{
    int pin = lua_gpio_check_pin(L, 1, true);
    lua_Integer level = claw_lua_hw_check_int_range(L, 2, 0, 1, "gpio level");

    bool newly_claimed = false;
    lua_gpio_t *gpio = lua_gpio_claim(L, pin, &newly_claimed);
    esp_err_t err = gpio_set_level(pin, (uint32_t)level);
    if (err != ESP_OK) {
        lua_gpio_rollback_claim(gpio, newly_claimed);
        claw_lua_hw_check_err(L, err, "gpio_set_level");
    }

    return 0;
}

static int lua_driver_gpio_get_level(lua_State *L)
{
    int pin = lua_gpio_check_pin(L, 1, false);

    (void)lua_gpio_claim(L, pin, NULL);
    lua_pushinteger(L, gpio_get_level(pin));
    return 1;
}

static void IRAM_ATTR lua_gpio_isr_handler(void *arg)
{
    lua_gpio_handle_t *ud = (lua_gpio_handle_t *)arg;
    if (!ud || !ud->queue) {
        return;
    }
    lua_gpio_event_t evt = {
        .level = gpio_get_level(ud->pin),
        .timestamp_us = esp_timer_get_time(),
    };
    bool yield = false;
    (void)claw_lua_event_queue_push_from_isr(ud->queue, &evt, &yield);
    /* Disarm level-triggered interrupts in ISR until wait_event consumes to avoid IWDT storms. */
    if (ud->intr == GPIO_INTR_LOW_LEVEL || ud->intr == GPIO_INTR_HIGH_LEVEL) {
        atomic_store_explicit(&ud->intr_disarmed, true, memory_order_release);
        (void)gpio_intr_disable(ud->pin);
    }
    if (yield) {
        portYIELD_FROM_ISR();
    }
}

static esp_err_t lua_gpio_handle_destroy(void *raw)
{
    lua_gpio_handle_t *ud = raw;
    if (!ud) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);

    esp_err_t first_err = ESP_OK;
    if (ud->isr_attached) {
        /* Quiesce and remove the ISR handler before deleting the event queue it pushes into. */
        esp_err_t intr_err = gpio_intr_disable(ud->pin);
        esp_err_t rm_err = gpio_isr_handler_remove(ud->pin);
        ud->isr_attached = false;
        if (intr_err != ESP_OK) {
            first_err = intr_err;
        }
        if (rm_err != ESP_OK && first_err == ESP_OK) {
            first_err = rm_err;
        }
    }
    if (ud->queue && !ud->isr_attached) {
        claw_lua_event_queue_delete(ud->queue);
        ud->queue = NULL;
    }
    if (ud->lease.id && !ud->isr_attached) {
        esp_err_t reset_err = gpio_reset_pin(ud->pin);
        esp_err_t rel_err = claw_lua_hw_release(&ud->lease);
        if (reset_err != ESP_OK && first_err == ESP_OK) {
            first_err = reset_err;
        }
        if (rel_err != ESP_OK && first_err == ESP_OK) {
            first_err = rel_err;
        }
    }
    return first_err;
}

static lua_gpio_handle_t *lua_gpio_handle_get_ud(lua_State *L, int idx)
{
    lua_gpio_handle_t *ud = claw_lua_hw_check_handle(L, idx, LUA_DRIVER_GPIO_HANDLE_MT);
    if (!ud->lease.id) {
        luaL_error(L, "gpio.handle: closed handle");
    }
    return ud;
}

static int lua_driver_gpio_new(lua_State *L)
{
    int pin = lua_gpio_check_pin(L, 1, false);
    int mode_idx = 0;
    int pull_idx = 0;
    int intr_idx = 0;
    bool has_level = false;
    int initial_level = 0;
    bool has_drive = false;
    gpio_drive_cap_t drive_cap = GPIO_DRIVE_CAP_DEFAULT;
    int queue_size = LUA_DRIVER_GPIO_DEF_QUEUE_SIZE;

    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        claw_lua_hw_check_table_keys(L, 2, s_gpio_opt_keys, "gpio.new");

        mode_idx = claw_lua_hw_opt_enum_field(L, 2, "mode", s_mode_names, 0);
        pull_idx = claw_lua_hw_opt_enum_field(L, 2, "pull", s_pull_names, 0);
        intr_idx = claw_lua_hw_opt_enum_field(L, 2, "intr", s_intr_names, 0);

        lua_getfield(L, 2, "level");
        if (!lua_isnil(L, -1)) {
            initial_level = (int)claw_lua_hw_check_int_range(L, -1, 0, 1, "gpio.new 'level'");
            has_level = true;
        }
        lua_pop(L, 1);

        lua_getfield(L, 2, "drive");
        if (!lua_isnil(L, -1)) {
            has_drive = true;
            if (lua_type(L, -1) == LUA_TSTRING) {
                lua_pop(L, 1);
                drive_cap = s_drives[claw_lua_hw_opt_enum_field(L, 2, "drive", s_drive_names, 0)];
            } else {
                drive_cap = (gpio_drive_cap_t)claw_lua_hw_check_int_range(
                                L, -1, GPIO_DRIVE_CAP_0, GPIO_DRIVE_CAP_3, "gpio.new 'drive'");
                lua_pop(L, 1);
            }
        } else {
            lua_pop(L, 1);
        }

        queue_size = (int)claw_lua_hw_opt_int_field(
                         L, 2, "queue_size", LUA_DRIVER_GPIO_DEF_QUEUE_SIZE, 1, LUA_DRIVER_GPIO_MAX_QUEUE_SIZE);
    }

    gpio_mode_t mode = s_modes[mode_idx];
    gpio_pull_mode_t pull = s_pulls[pull_idx];
    gpio_int_type_t intr = s_intr_types[intr_idx];
    bool need_output = (mode & GPIO_MODE_DEF_OUTPUT) != 0;
    if (need_output && !GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
        return luaL_error(L, "gpio.new: GPIO%d is input-only", pin);
    }

    lua_gpio_handle_t *ud = (lua_gpio_handle_t *)lua_newuserdata(L, sizeof(*ud));
    *ud = (lua_gpio_handle_t) {
        .pin = pin,
        .mode = mode,
        .pull = pull,
        .intr = intr,
        .mode_idx = mode_idx,
        .pull_idx = pull_idx,
        .intr_idx = intr_idx,
        .last_level = has_level ? initial_level : 0,
    };
    atomic_init(&ud->intr_disarmed, false);
    claw_lua_hw_handle_init(L, &ud->base, LUA_DRIVER_GPIO_HANDLE_MT, lua_gpio_handle_destroy);

    esp_err_t err = claw_lua_hw_claim_gpio(L, &ud->lease, NULL, pin);
    if (err == ESP_OK) {
        err = gpio_reset_pin(pin);
    }
    if (err == ESP_OK && need_output && has_level) {
        /* Set output latch before enabling output driver to prevent startup glitches. */
        err = gpio_set_level(pin, (uint32_t)initial_level);
    }
    if (err == ESP_OK) {
        /* Keep interrupts disabled until ud->queue and the ISR handler are attached. */
        gpio_config_t io_cfg = {
            .pin_bit_mask = 1ULL << pin,
                                 .mode = mode,
                                 .pull_up_en = (pull == GPIO_PULLUP_ONLY || pull == GPIO_PULLUP_PULLDOWN)
                                 ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
                                 .pull_down_en = (pull == GPIO_PULLDOWN_ONLY || pull == GPIO_PULLUP_PULLDOWN)
                                 ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
                                 .intr_type = GPIO_INTR_DISABLE,
        };
        err = gpio_config(&io_cfg);
    }
    if (err == ESP_OK && has_drive) {
        err = gpio_set_drive_capability(pin, drive_cap);
    }
    if (err != ESP_OK) {
        (void)lua_gpio_handle_destroy(ud);
        claw_lua_hw_check_err(L, err, "gpio.new");
    }

    claw_lua_hw_handle_attach(L, &ud->base);

    if (intr != GPIO_INTR_DISABLE) {
        const claw_lua_event_queue_config_t qcfg = {
            .capacity = (size_t)queue_size,
            .item_size = sizeof(lua_gpio_event_t),
            .overflow = CLAW_LUA_EVENT_QUEUE_DROP_OLDEST,
            .kind = "gpio.events",
        };
        /* Pass NULL so ud->base.guard owns detaching the ISR before deleting the queue. */
        err = claw_lua_event_queue_create(NULL, &qcfg, &ud->queue);
        if (err == ESP_OK) {
            err = gpio_install_isr_service(0);
            if (err == ESP_ERR_INVALID_STATE) {
                err = ESP_OK;
            }
        }
        if (err == ESP_OK) {
            err = gpio_isr_handler_add(pin, lua_gpio_isr_handler, ud);
        }
        if (err == ESP_OK) {
            ud->isr_attached = true;
            err = gpio_set_intr_type(pin, intr);
        }
        if (err == ESP_OK) {
            err = gpio_intr_enable(pin);
        }
        if (err != ESP_OK) {
            (void)lua_gpio_handle_destroy(ud);
            claw_lua_hw_check_err(L, err, "gpio.new intr");
        }
    }

    return 1;
}

static int lua_gpio_handle_set_level(lua_State *L)
{
    lua_gpio_handle_t *ud = lua_gpio_handle_get_ud(L, 1);
    if ((ud->mode & GPIO_MODE_DEF_OUTPUT) == 0) {
        return luaL_error(L, "gpio: pin %d is not configured for output", ud->pin);
    }
    lua_Integer level = claw_lua_hw_check_int_range(L, 2, 0, 1, "gpio level");
    esp_err_t err = gpio_set_level(ud->pin, (uint32_t)level);
    claw_lua_hw_check_err(L, err, "gpio set_level");
    ud->last_level = (int)level;
    return 0;
}

static int lua_gpio_handle_get_level(lua_State *L)
{
    lua_gpio_handle_t *ud = lua_gpio_handle_get_ud(L, 1);
    lua_pushinteger(L, gpio_get_level(ud->pin));
    return 1;
}

static int lua_gpio_handle_toggle(lua_State *L)
{
    lua_gpio_handle_t *ud = lua_gpio_handle_get_ud(L, 1);
    if ((ud->mode & GPIO_MODE_DEF_OUTPUT) == 0) {
        return luaL_error(L, "gpio: pin %d is not configured for output", ud->pin);
    }
    int cur = (ud->mode & GPIO_MODE_DEF_INPUT) ? gpio_get_level(ud->pin) : ud->last_level;
    int next = cur ? 0 : 1;
    esp_err_t err = gpio_set_level(ud->pin, (uint32_t)next);
    claw_lua_hw_check_err(L, err, "gpio toggle");
    ud->last_level = next;
    lua_pushinteger(L, next);
    return 1;
}

static int lua_gpio_handle_wait_event(lua_State *L)
{
    lua_gpio_handle_t *ud = lua_gpio_handle_get_ud(L, 1);
    lua_gpio_event_t evt = {0};
    if (!claw_lua_hw_wait_event(L, ud->queue, 2, &evt)) {
        return 2;
    }
    if (atomic_exchange_explicit(&ud->intr_disarmed, false, memory_order_acq_rel)) {
        esp_err_t err = gpio_intr_enable(ud->pin);
        claw_lua_hw_check_err(L, err, "gpio intr enable");
    }

    lua_createtable(L, 0, 2);
    lua_pushinteger(L, evt.level);
    lua_setfield(L, -2, "level");
    lua_pushinteger(L, (lua_Integer)evt.timestamp_us);
    lua_setfield(L, -2, "timestamp_us");
    return 1;
}

static int lua_gpio_handle_info(lua_State *L)
{
    lua_gpio_handle_t *ud = lua_gpio_handle_get_ud(L, 1);
    lua_createtable(L, 0, 5);
    lua_pushinteger(L, ud->pin);
    lua_setfield(L, -2, "pin");
    lua_pushstring(L, s_mode_names[ud->mode_idx]);
    lua_setfield(L, -2, "mode");
    lua_pushstring(L, s_pull_names[ud->pull_idx]);
    lua_setfield(L, -2, "pull");
    lua_pushstring(L, s_intr_names[ud->intr_idx]);
    lua_setfield(L, -2, "intr");
    lua_pushboolean(L, false);
    lua_setfield(L, -2, "closed");
    return 1;
}

static bool lua_gpio_handle_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_gpio_handle_t *ud =
        (lua_gpio_handle_t *)luaL_testudata(L, index, LUA_DRIVER_GPIO_HANDLE_MT);
    if (!ud || !ud->lease.id || ud->base.closing || !ud->queue) {
        return false;
    }
    *out = claw_lua_event_queue_source(ud->queue);
    return out->ops != NULL;
}

static const claw_lua_wait_adapter_t s_gpio_wait_adapter = {
    .get_source = lua_gpio_handle_get_source,
};

int luaopen_gpio(lua_State *L)
{
    static const luaL_Reg s_legacy_meta[] = {
        {"__gc", lua_gpio_gc},
        {NULL, NULL}
    };
    static const luaL_Reg s_handle_methods[] = {
        {"set_level", lua_gpio_handle_set_level},
        {"get_level", lua_gpio_handle_get_level},
        {"toggle", lua_gpio_handle_toggle},
        {"wait_event", lua_gpio_handle_wait_event},
        {"info", lua_gpio_handle_info},
        {NULL, NULL}
    };
    static const luaL_Reg s_lib[] = {
        {"new", lua_driver_gpio_new},
        {"close", lua_driver_gpio_close},
        {"set_direction", lua_driver_gpio_set_direction},
        {"set_level", lua_driver_gpio_set_level},
        {"get_level", lua_driver_gpio_get_level},
        {NULL, NULL}
    };
    claw_lua_hw_register_metatable(L, LUA_DRIVER_GPIO_LEGACY_MT, s_legacy_meta, NULL);
    claw_lua_hw_register_handle_mt(L, LUA_DRIVER_GPIO_HANDLE_MT, s_handle_methods, &s_gpio_wait_adapter);
    luaL_newlib(L, s_lib);
    return 1;
}

esp_err_t lua_driver_gpio_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "gpio", luaopen_gpio, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_driver_gpio_desc, "gpio", lua_driver_gpio_register);
