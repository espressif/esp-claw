/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "claw_agent.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Scripted stand-in for the Rust agent runtime behind claw_agent.h, linked through -Wl,--wrap on every target so the
 * same cases run on linux and on chips. Each Session has an event queue fed by the test; receive never blocks.
 */
typedef struct {
    atomic_uint submits;         /*!< claw_agent_session_submit() calls */
    atomic_uint responses;       /*!< claw_agent_session_respond() calls */
    atomic_uint interrupt_order; /*!< Global sequence number of the latest interrupt */
    atomic_uint submit_order;    /*!< Global sequence number of the latest submit */
    atomic_uint allocated;       /*!< Strings copied into queued events */
    atomic_uint frees;           /*!< Strings released by claw_agent_event_free() */
    atomic_bool fail_submit;     /*!< Fail submit and input_begin with ESP_FAIL */
    atomic_bool hold_close;      /*!< Close without queueing CLOSED */
    atomic_bool hold_submit;     /*!< Block submit until cleared; submit_held reports the wait */
    atomic_bool submit_held;
    atomic_bool hold_input;      /*!< Keep input_poll pending */
    atomic_uint receive_failure_id;  /*!< One-shot transient ESP_ERR_NO_MEM receive for this Session */
    atomic_uint terminal_failure_id; /*!< One-shot terminal ESP_ERR_NOT_FOUND receive for this Session */
    _Atomic uint64_t input_token;    /*!< Operation returned by the latest input_begin */
    atomic_uint skill_changes;       /*!< claw_agent_skill_publish() and claw_agent_skill_remove() calls */
    atomic_int skill_result;         /*!< Result returned by publish and remove; ESP_OK after reset */
    atomic_uint history_reads;       /*!< claw_agent_session_read_history() calls */
    atomic_size_t history_min_bytes; /*!< Buffers below this size get ESP_ERR_INVALID_SIZE */
    atomic_size_t active_subagents;  /*!< Active background subagents reported to host */
    const char *history_json;        /*!< Borrowed history document; NULL returns an empty idle history */
} claw_agent_double_state_t;

extern claw_agent_double_state_t claw_agent_double;

/* Drop every Session and queued event and clear all counters and switches. */
void claw_agent_double_reset(void);

void claw_agent_double_emit(uint32_t id, claw_agent_event_kind_t kind, uint32_t value, const char *text);

void claw_agent_double_enqueue(uint32_t id, const claw_agent_event_t *event);

bool claw_agent_double_is_open(uint32_t id);

/* Queue CLOSED on every open Session except keep. */
void claw_agent_double_close_all_except(uint32_t keep);

#ifdef __cplusplus
}
#endif
