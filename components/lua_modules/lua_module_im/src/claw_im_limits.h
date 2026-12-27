/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum buffer size in bytes for Telegram bot token strings, including NUL terminator
 */
#define CLAW_IM_TELEGRAM_TOKEN_BYTES 192

/**
 * @brief Maximum buffer size in bytes for QQ app ID strings, including NUL terminator
 */
#define CLAW_IM_QQ_APP_ID_BYTES 64

/**
 * @brief Maximum buffer size in bytes for QQ app secret strings, including NUL terminator
 */
#define CLAW_IM_QQ_SECRET_BYTES 128

/**
 * @brief Maximum buffer size in bytes for Feishu app ID strings, including NUL terminator
 */
#define CLAW_IM_FEISHU_APP_ID_BYTES 64

/**
 * @brief Maximum buffer size in bytes for Feishu app secret strings, including NUL terminator
 */
#define CLAW_IM_FEISHU_SECRET_BYTES 256

/**
 * @brief Maximum buffer size in bytes for WeChat token strings, including NUL terminator
 */
#define CLAW_IM_WECHAT_TOKEN_BYTES 256

/**
 * @brief Maximum buffer size in bytes for WeChat API and CDN base URL strings, including NUL terminator
 */
#define CLAW_IM_WECHAT_URL_BYTES 160

#ifdef __cplusplus
}
#endif
