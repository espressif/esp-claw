/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Session persistence and routing policy attached to an event
 */
typedef enum {
    CLAW_SESSION_POLICY_CHAT = 0,      /*!< Persistent interactive chat session */
    CLAW_SESSION_POLICY_TRIGGER = 1,   /*!< Trigger-scoped session */
    CLAW_SESSION_POLICY_GLOBAL = 2,    /*!< Shared global session */
    CLAW_SESSION_POLICY_EPHEMERAL = 3, /*!< Ephemeral session discarded after completion */
    CLAW_SESSION_POLICY_NOSAVE = 4,    /*!< Session whose transcript is not persisted */
} claw_session_policy_t;

/**
 * @brief Maximum UTF-8 byte length of claw_event_t::text
 */
#define CLAW_EVENT_MAX_TEXT_BYTES (64 * 1024)

/**
 * @brief Maximum UTF-8 byte length of claw_event_t::payload_json
 */
#define CLAW_EVENT_MAX_PAYLOAD_BYTES (64 * 1024)

/**
 * @brief Event envelope exchanged across IM channels, router, scheduler, and Agent
 */
typedef struct {
    char event_id[48];                    /*!< Unique event identifier */
    char source[32];                      /*!< Originating subsystem or producer name */
    char event_type[32];                  /*!< Event type discriminator */
    char source_channel[16];              /*!< Source channel identifier */
    char target_channel[16];              /*!< Target channel identifier */
    char source_endpoint[64];             /*!< Source endpoint identifier */
    char target_endpoint[96];             /*!< Target endpoint identifier */
    char chat_id[96];                     /*!< Conversation or chat identifier */
    char sender_id[96];                   /*!< Sender identifier */
    char message_id[96];                  /*!< Message identifier */
    char correlation_id[96];              /*!< Correlation identifier for tracing related events */
    char content_type[24];                /*!< Content MIME or media type */
    int64_t timestamp_ms;                 /*!< Event timestamp in milliseconds */
    uint32_t session_id;                  /*!< Numeric AgentSystem session ID selected by the source */
    uint32_t request_id;                  /*!< Zero for a new submit; non-zero only to resume an input request */
    claw_session_policy_t session_policy; /*!< Session routing and persistence policy */
    char *text;                           /*!< Optional UTF-8 text body, bounded by CLAW_EVENT_MAX_TEXT_BYTES */
    char *payload_json;                   /*!< Optional UTF-8 JSON payload, bounded by CLAW_EVENT_MAX_PAYLOAD_BYTES */
} claw_event_t;

/**
 * @brief Validate and deep-copy a borrowed event envelope into an empty destination
 *
 *        Fixed fields, text, and payload_json must be bounded valid UTF-8. Validation or
 *        allocation failure zeroes dst; aliased src == dst is rejected without modifying it.
 *        Publication and authority validation belong to the receiving service.
 *
 * @note Only the clone owns its heap allocations. Release dst with claw_event_free() exactly
 *       once before discarding or reusing it.
 *
 * @param[in]  src  Source event envelope to clone
 * @param[out] dst  Empty destination envelope receiving the clone
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   src or dst is NULL, src == dst, invalid session_policy, or invalid UTF-8
 *       - ESP_ERR_INVALID_SIZE  A fixed field is not NUL-terminated, or text/payload_json exceeds its limit
 *       - ESP_ERR_NO_MEM        Out of memory duplicating text or payload_json
 */
esp_err_t claw_event_clone(const claw_event_t *src, claw_event_t *dst);

/**
 * @brief Release heap allocations owned by an event envelope and zero the struct
 *
 * @param[in,out] event  Event envelope to clear, NULL is ignored
 */
void claw_event_free(claw_event_t *event);

/**
 * @brief Convert a session policy enum value to its canonical string name
 *
 * @param[in] policy  Session policy value
 *
 * @return Static policy name string, or NULL if policy is unknown
 */
const char *claw_event_session_policy_to_string(claw_session_policy_t policy);

#ifdef __cplusplus
}
#endif
