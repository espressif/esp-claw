/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Parsed cron expression; each mask bit marks an allowed field value
 */
typedef struct {
    uint64_t minute;    /*!< Bits 0..59 */
    uint32_t hour;      /*!< Bits 0..23 */
    uint32_t mday;      /*!< Bits 1..31 */
    uint16_t month;     /*!< Bits 1..12 */
    uint8_t wday;       /*!< Bits 0..6, Sunday is 0 */
    bool mday_star;     /*!< Day-of-month field starts with `*` */
    bool wday_star;     /*!< Day-of-week field starts with `*` */
} claw_scheduler_cron_t;

/**
 * @brief Parse a Vixie/cronie style expression
 *
 *        Accepts five fields (numbers, names, `*`, lists, ranges and steps) or one of the
 *        @yearly, @annually, @monthly, @weekly, @daily, @midnight and @hourly macros.
 *
 * @param[in]  expr  NUL-terminated expression
 * @param[out] out   Parsed expression
 *
 * @return true when the expression is syntactically valid
 */
bool claw_scheduler_cron_parse(const char *expr, claw_scheduler_cron_t *out);

/**
 * @brief Check that some calendar date satisfies the day-of-month and month fields
 *
 * @param[in] cron  Parsed expression
 *
 * @return false for expressions such as `0 0 30 2 *` that can never fire
 */
bool claw_scheduler_cron_can_fire(const claw_scheduler_cron_t *cron);

/**
 * @brief Find the first local-time minute strictly after anchor_ms that matches
 *
 * @param[in]  cron         Parsed expression
 * @param[in]  anchor_ms    Unix epoch milliseconds
 * @param[out] out_next_ms  Next match in Unix epoch milliseconds
 *
 * @return true when a match exists within the search window
 */
bool claw_scheduler_cron_next(const claw_scheduler_cron_t *cron, int64_t anchor_ms, int64_t *out_next_ms);
