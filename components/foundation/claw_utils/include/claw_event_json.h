/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Typed envelope codec shared by Lua event publication and router emit actions.
#pragma once
#include "claw_event.h"
#include "cJSON.h"

// Strict field names/types; numeric IDs and timestamps use decimal strings.
// Owns text/payload on success; clear with claw_event_free. Empty dst required.
// Metadata never establishes caller authority. Missing event_id is generated
// by the receiving service. source and event_type are required.
esp_err_t claw_event_from_json(const cJSON *json, claw_event_t *out);
