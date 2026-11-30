/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Scripted Rust FFI Session double: per-Session event queues, failure/hold switches and string accounting.
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include "claw_agent.h"

// Call counters; *_order record the global sequence number of the latest interrupt/submit.
extern atomic_uint submits, responses, interrupt_order, submit_order;
// Strings copied into queued events versus strings released by claw_agent_event_free().
extern atomic_uint allocated, frees;
// fail_submit fails submit/input_begin; hold_close suppresses CLOSED on close; hold_submit blocks submit
// (submit_held reports it); hold_input keeps input_poll pending.
extern atomic_bool fail_submit, hold_close, hold_submit, submit_held, hold_input;
// One-shot receive failure for the given Session: transient ESP_ERR_NO_MEM or terminal ESP_ERR_NOT_FOUND.
extern atomic_uint receive_failure_id, terminal_failure_id;
// Operation token returned by the latest claw_agent_session_input_begin().
extern uint64_t input_token;

void mock_emit(uint32_t id, claw_agent_event_kind_t kind, uint32_t value, const char *text);
void mock_enqueue(uint32_t id, const claw_agent_event_t *event);
bool mock_session_is_open(uint32_t id);
// Queue CLOSED on every open Session except `keep`.
void mock_close_all_except(uint32_t keep);
