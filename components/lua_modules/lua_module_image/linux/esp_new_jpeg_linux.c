/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stddef.h>

#include "esp_jpeg_dec.h"
#include "esp_jpeg_enc.h"

jpeg_error_t jpeg_dec_open(jpeg_dec_config_t *config, jpeg_dec_handle_t *jpeg_dec)
{
    (void)config;
    *jpeg_dec = NULL;
    return JPEG_ERR_FAIL;
}

jpeg_error_t jpeg_dec_parse_header(jpeg_dec_handle_t jpeg_dec, jpeg_dec_io_t *io, jpeg_dec_header_info_t *out_info)
{
    (void)jpeg_dec;
    (void)io;
    (void)out_info;
    return JPEG_ERR_FAIL;
}

jpeg_error_t jpeg_dec_process(jpeg_dec_handle_t jpeg_dec, jpeg_dec_io_t *io)
{
    (void)jpeg_dec;
    (void)io;
    return JPEG_ERR_FAIL;
}

jpeg_error_t jpeg_dec_close(jpeg_dec_handle_t jpeg_dec)
{
    (void)jpeg_dec;
    return JPEG_ERR_OK;
}

jpeg_error_t jpeg_enc_open(jpeg_enc_config_t *info, jpeg_enc_handle_t *jpeg_enc)
{
    (void)info;
    *jpeg_enc = NULL;
    return JPEG_ERR_FAIL;
}

jpeg_error_t jpeg_enc_process(const jpeg_enc_handle_t jpeg_enc, const uint8_t *in_buf, int inbuf_size, uint8_t *out_buf,
                              int outbuf_size, int *out_size)
{
    (void)jpeg_enc;
    (void)in_buf;
    (void)inbuf_size;
    (void)out_buf;
    (void)outbuf_size;
    *out_size = 0;
    return JPEG_ERR_FAIL;
}

jpeg_error_t jpeg_enc_close(jpeg_enc_handle_t jpeg_enc)
{
    (void)jpeg_enc;
    return JPEG_ERR_OK;
}
