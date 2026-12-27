/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_jpeg.h"
#include "claw_utils_file.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define JPEG_MAX_DIMENSION 65535
#define JPEG_MCU 16
#define JPEG_BLOCK 8
#define JPEG_BLOCK_PIXELS 64
#define JPEG_CHROMA_SUM_SHIFT 2 /* Each chroma sample averages a 2x2 group */
#define JPEG_LEVEL_SHIFT 128.0f
#define JPEG_OUT_CHUNK 512
#define JPEG_DC_SYMBOLS 12
#define JPEG_AC_SYMBOLS 256
#define JPEG_AC_ZRL 0xF0
#define JPEG_AC_EOB 0x00
#define JPEG_AC_MAX 1023  /* Largest magnitude in AC category 10 */
#define JPEG_DC_MAX 2047  /* Largest magnitude in DC category 11 */
#define JPEG_WORK_ALIGN 8
#define JPEG_RGB_SCALE_SHIFT 16
#define JPEG_CHROMA_OFFSET ((128 << JPEG_RGB_SCALE_SHIFT) + (1 << (JPEG_RGB_SCALE_SHIFT - 1)) - 1)

enum {
    JPEG_LUMA,
    JPEG_CHROMA,
    JPEG_TABLES,
};

/* Zigzag position -> natural (row-major) index. */
static const uint8_t s_natural_order[JPEG_BLOCK_PIXELS] = {
    0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22,
    15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
};

/* ITU T.81 Annex K.1 quantization tables, natural order. */
static const uint8_t s_base_quant[JPEG_TABLES][JPEG_BLOCK_PIXELS] = {
    {
        16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55,
        14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
        18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92,
        49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99,
    },
    {
        17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
        24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
        99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    },
};

/* ITU T.81 Annex K.3 Huffman tables: code counts per length 1..16, then symbols. */
static const uint8_t s_dc_bits[JPEG_TABLES][16] = {
    {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0},
    {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0},
};
static const uint8_t s_dc_values[JPEG_DC_SYMBOLS] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t s_ac_bits[JPEG_TABLES][16] = {
    {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d},
    {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77},
};
static const uint8_t s_ac_values[JPEG_TABLES][162] = {
    {
        0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
        0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
        0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
        0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
        0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
        0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
        0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
        0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
        0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
        0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
        0xf9, 0xfa,
    },
    {
        0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
        0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
        0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
        0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
        0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
        0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
        0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
        0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
        0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
        0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
        0xf9, 0xfa,
    },
};

/* AAN DCT output scale per row/column index. */
static const float s_aan_scale[JPEG_BLOCK] = {
    1.0f, 1.387039845f, 1.306562965f, 1.175875602f, 1.0f, 0.785694958f, 0.541196100f, 0.275899379f,
};

typedef struct {
    uint16_t code;
    uint8_t size;
} jpeg_huff_t;

typedef struct {
    const claw_jpeg_config_t *config;
    FILE *file;
    esp_err_t error;
    size_t total;
    size_t out_count;
    uint32_t bits;
    unsigned bit_count;
    uint32_t padded_width;
    int dc_prev[3];
    uint8_t quant[JPEG_TABLES][JPEG_BLOCK_PIXELS];
    float divisor[JPEG_TABLES][JPEG_BLOCK_PIXELS];
    jpeg_huff_t dc[JPEG_TABLES][JPEG_DC_SYMBOLS];
    jpeg_huff_t ac[JPEG_TABLES][JPEG_AC_SYMBOLS];
    uint8_t out[JPEG_OUT_CHUNK];
} jpeg_encoder_t;

static uint32_t padded_width(uint32_t width)
{
    return (width + JPEG_MCU - 1) & ~(uint32_t)(JPEG_MCU - 1);
}

static size_t align_up(size_t value)
{
    return (value + JPEG_WORK_ALIGN - 1) & ~(size_t)(JPEG_WORK_ALIGN - 1);
}

size_t claw_jpeg_work_bytes(uint32_t width)
{
    if (!width || width > JPEG_MAX_DIMENSION) {
        return 0;
    }
    /* A 16-row luma strip plus 8-row Cb and Cr sums at half width. */
    size_t planes = (size_t)padded_width(width) * JPEG_MCU + 2 * (size_t)(padded_width(width) / 2) * JPEG_BLOCK * sizeof(uint16_t);
    return JPEG_WORK_ALIGN + align_up(sizeof(jpeg_encoder_t)) + planes;
}

static void flush_out(jpeg_encoder_t *enc)
{
    if (enc->error == ESP_OK && enc->out_count) {
        enc->total += enc->out_count;
        if (enc->total > enc->config->max_bytes) {
            enc->error = ESP_ERR_INVALID_SIZE;
        } else if (fwrite(enc->out, 1, enc->out_count, enc->file) != enc->out_count) {
            enc->error = ESP_FAIL;
        }
    }
    enc->out_count = 0;
}

static void put_byte(jpeg_encoder_t *enc, uint8_t value)
{
    enc->out[enc->out_count++] = value;
    if (enc->out_count == JPEG_OUT_CHUNK) {
        flush_out(enc);
    }
}

static void put_u16(jpeg_encoder_t *enc, uint16_t value)
{
    put_byte(enc, value >> 8);
    put_byte(enc, value & 0xff);
}

static void put_bits(jpeg_encoder_t *enc, uint32_t code, unsigned size)
{
    enc->bits = (enc->bits << size) | (code & ((1U << size) - 1));
    enc->bit_count += size;
    while (enc->bit_count >= 8) {
        uint8_t value = enc->bits >> (enc->bit_count - 8);
        put_byte(enc, value);
        if (value == 0xff) {
            put_byte(enc, 0); // Byte stuffing keeps entropy data from looking like a marker.
        }
        enc->bit_count -= 8;
    }
    enc->bits &= (1U << enc->bit_count) - 1;
}

static void build_huffman(const uint8_t bits[16], const uint8_t *values, jpeg_huff_t *table)
{
    uint16_t code = 0;
    size_t k = 0;
    for (unsigned length = 1; length <= 16; ++length) {
        for (unsigned i = 0; i < bits[length - 1]; ++i, ++k) {
            table[values[k]] = (jpeg_huff_t) {
                .code = code++, .size = (uint8_t)length
            };
        }
        code <<= 1;
    }
}

static void init_tables(jpeg_encoder_t *enc, uint8_t quality)
{
    int scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;
    for (int t = 0; t < JPEG_TABLES; ++t) {
        for (int i = 0; i < JPEG_BLOCK_PIXELS; ++i) {
            int q = (s_base_quant[t][i] * scale + 50) / 100;
            q = q < 1 ? 1 : q > 255 ? 255 : q;
            enc->quant[t][i] = (uint8_t)q;
            enc->divisor[t][i] = 1.0f / (q * s_aan_scale[i / JPEG_BLOCK] * s_aan_scale[i % JPEG_BLOCK] * JPEG_BLOCK);
        }
        build_huffman(s_dc_bits[t], s_dc_values, enc->dc[t]);
        build_huffman(s_ac_bits[t], s_ac_values[t], enc->ac[t]);
    }
}

static void write_huffman_table(jpeg_encoder_t *enc, uint8_t class_id, const uint8_t bits[16], const uint8_t *values)
{
    unsigned count = 0;
    put_byte(enc, class_id);
    for (int i = 0; i < 16; ++i) {
        put_byte(enc, bits[i]);
        count += bits[i];
    }
    for (unsigned i = 0; i < count; ++i) {
        put_byte(enc, values[i]);
    }
}

static void write_headers(jpeg_encoder_t *enc)
{
    static const uint8_t jfif[] = {'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0};
    put_u16(enc, 0xffd8); // SOI
    put_u16(enc, 0xffe0); // APP0 JFIF
    put_u16(enc, 2 + sizeof(jfif));
    for (size_t i = 0; i < sizeof(jfif); ++i) {
        put_byte(enc, jfif[i]);
    }
    put_u16(enc, 0xffdb); // DQT, both tables in zigzag order
    put_u16(enc, 2 + JPEG_TABLES * (1 + JPEG_BLOCK_PIXELS));
    for (int t = 0; t < JPEG_TABLES; ++t) {
        put_byte(enc, (uint8_t)t);
        for (int k = 0; k < JPEG_BLOCK_PIXELS; ++k) {
            put_byte(enc, enc->quant[t][s_natural_order[k]]);
        }
    }
    put_u16(enc, 0xffc0); // SOF0: Y sampled 2x2, Cb and Cr 1x1
    put_u16(enc, 17);
    put_byte(enc, 8);
    put_u16(enc, (uint16_t)enc->config->height);
    put_u16(enc, (uint16_t)enc->config->width);
    put_byte(enc, 3);
    static const uint8_t components[] = {1, 0x22, JPEG_LUMA, 2, 0x11, JPEG_CHROMA, 3, 0x11, JPEG_CHROMA};
    for (size_t i = 0; i < sizeof(components); ++i) {
        put_byte(enc, components[i]);
    }
    put_u16(enc, 0xffc4); // DHT
    put_u16(enc, (uint16_t)(2 + 2 * (17 + JPEG_DC_SYMBOLS) + 2 * (17 + sizeof(s_ac_values[0]))));
    for (int t = 0; t < JPEG_TABLES; ++t) {
        write_huffman_table(enc, (uint8_t)t, s_dc_bits[t], s_dc_values);
        write_huffman_table(enc, (uint8_t)(0x10 | t), s_ac_bits[t], s_ac_values[t]);
    }
    put_u16(enc, 0xffda); // SOS
    static const uint8_t scan[] = {3, 1, 0x00, 2, 0x11, 3, 0x11, 0, 63, 0};
    put_u16(enc, 2 + sizeof(scan));
    for (size_t i = 0; i < sizeof(scan); ++i) {
        put_byte(enc, scan[i]);
    }
}

/* AAN forward DCT; the output scale is folded into the quantization divisors. */
static void fdct(float *data)
{
    for (int pass = 0; pass < 2; ++pass) {
        int step = pass ? JPEG_BLOCK : 1, next = pass ? 1 : JPEG_BLOCK;
        for (int i = 0; i < JPEG_BLOCK; ++i) {
            float *p = data + i * next;
            float t0 = p[0] + p[7 * step], t7 = p[0] - p[7 * step];
            float t1 = p[step] + p[6 * step], t6 = p[step] - p[6 * step];
            float t2 = p[2 * step] + p[5 * step], t5 = p[2 * step] - p[5 * step];
            float t3 = p[3 * step] + p[4 * step], t4 = p[3 * step] - p[4 * step];
            float t10 = t0 + t3, t13 = t0 - t3, t11 = t1 + t2, t12 = t1 - t2;
            p[0] = t10 + t11;
            p[4 * step] = t10 - t11;
            float z1 = (t12 + t13) * 0.707106781f;
            p[2 * step] = t13 + z1;
            p[6 * step] = t13 - z1;
            t10 = t4 + t5;
            t11 = t5 + t6;
            t12 = t6 + t7;
            float z5 = (t10 - t12) * 0.382683433f;
            float z2 = 0.541196100f * t10 + z5, z4 = 1.306562965f * t12 + z5, z3 = t11 * 0.707106781f;
            float z11 = t7 + z3, z13 = t7 - z3;
            p[5 * step] = z13 + z2;
            p[3 * step] = z13 - z2;
            p[step] = z11 + z4;
            p[7 * step] = z11 - z4;
        }
    }
}

static unsigned magnitude_bits(int value)
{
    unsigned bits = 0;
    for (unsigned magnitude = value < 0 ? -value : value; magnitude; magnitude >>= 1) {
        ++bits;
    }
    return bits;
}

static void put_value(jpeg_encoder_t *enc, int value, unsigned bits)
{
    put_bits(enc, (uint32_t)(value < 0 ? value - 1 : value), bits);
}

static int clamp(int value, int limit)
{
    return value < -limit ? -limit : value > limit ? limit : value;
}

static void encode_block(jpeg_encoder_t *enc, float block[JPEG_BLOCK_PIXELS], int table, int *dc_prev)
{
    fdct(block);
    int coeff[JPEG_BLOCK_PIXELS];
    for (int k = 0; k < JPEG_BLOCK_PIXELS; ++k) {
        int n = s_natural_order[k];
        float v = block[n] * enc->divisor[table][n];
        coeff[k] = clamp((int)(v < 0 ? v - 0.5f : v + 0.5f), JPEG_AC_MAX);
    }
    int diff = clamp(coeff[0] - *dc_prev, JPEG_DC_MAX);
    *dc_prev += diff;
    unsigned bits = magnitude_bits(diff);
    put_bits(enc, enc->dc[table][bits].code, enc->dc[table][bits].size);
    put_value(enc, diff, bits);
    unsigned run = 0;
    for (int k = 1; k < JPEG_BLOCK_PIXELS; ++k) {
        if (!coeff[k]) {
            ++run;
            continue;
        }
        for (; run > 15; run -= 16) {
            put_bits(enc, enc->ac[table][JPEG_AC_ZRL].code, enc->ac[table][JPEG_AC_ZRL].size);
        }
        bits = magnitude_bits(coeff[k]);
        const jpeg_huff_t *symbol = &enc->ac[table][(run << 4) | bits];
        put_bits(enc, symbol->code, symbol->size);
        put_value(enc, coeff[k], bits);
        run = 0;
    }
    if (run) {
        put_bits(enc, enc->ac[table][JPEG_AC_EOB].code, enc->ac[table][JPEG_AC_EOB].size);
    }
}

static int clip_u8(int value)
{
    return value < 0 ? 0 : value > 255 ? 255 : value;
}

static void yuv_to_rgb(int y, int u, int v, int *r, int *g, int *b)
{
    /* Match BT.601 studio-swing YUV -> RGB used in image conversion. */
    int c = y > 16 ? y - 16 : 0;
    int d = u - 128;
    int e = v - 128;
    *r = clip_u8((298 * c + 409 * e + 128) >> 8);
    *g = clip_u8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clip_u8((298 * c + 516 * d + 128) >> 8);
}

static void pixel_rgb(const claw_jpeg_config_t *config, const uint8_t *row, uint32_t x, int *r, int *g, int *b)
{
    if (config->format == CLAW_JPEG_RGB565LE || config->format == CLAW_JPEG_RGB565BE) {
        unsigned color = config->format == CLAW_JPEG_RGB565LE ?
                         (row[x * 2] | ((unsigned)row[x * 2 + 1] << 8)) :
                         (((unsigned)row[x * 2] << 8) | row[x * 2 + 1]);
        unsigned r5 = color >> 11, g6 = (color >> 5) & 63, b5 = color & 31;
        *r = (int)((r5 << 3) | (r5 >> 2));
        *g = (int)((g6 << 2) | (g6 >> 4));
        *b = (int)((b5 << 3) | (b5 >> 2));
    } else if (config->format == CLAW_JPEG_YUYV || config->format == CLAW_JPEG_UYVY) {
        const uint8_t *pair = row + (size_t)(x & ~1U) * 2;
        bool yuyv = config->format == CLAW_JPEG_YUYV;
        int y = yuyv ? pair[(x & 1U) ? 2 : 0] : pair[(x & 1U) ? 3 : 1];
        int u = yuyv ? pair[1] : pair[0];
        int v = yuyv ? pair[3] : pair[2];
        yuv_to_rgb(y, u, v, r, g, b);
    } else if (config->format == CLAW_JPEG_GRAY8) {
        *r = *g = *b = row[x];
    } else if (config->format == CLAW_JPEG_RGBA8888) {
        // Composite straight alpha while assembling the strip, before chroma subsampling.
        const uint8_t *pixel = row + (size_t)x * 4;
        int a = pixel[3], inverse = UINT8_MAX - a;
        *r = (pixel[0] * a + (uint8_t)(config->background >> 16) * inverse + 127) / 255;
        *g = (pixel[1] * a + (uint8_t)(config->background >> 8) * inverse + 127) / 255;
        *b = (pixel[2] * a + (uint8_t)config->background * inverse + 127) / 255;
    } else {
        const uint8_t *pixel = row + (size_t)x * 3;
        bool bgr = config->format == CLAW_JPEG_BGR888;
        *r = pixel[bgr ? 2 : 0];
        *g = pixel[1];
        *b = pixel[bgr ? 0 : 2];
    }
}

/* Converts 16 source rows (edges replicated) to a luma strip and 2x2 chroma sums. */
static void load_strip(const jpeg_encoder_t *enc, uint32_t y0, uint8_t *luma, uint16_t *cb, uint16_t *cr)
{
    const claw_jpeg_config_t *config = enc->config;
    uint32_t width = enc->padded_width, half = width / 2;
    memset(cb, 0, (size_t)half * JPEG_BLOCK * sizeof(uint16_t));
    memset(cr, 0, (size_t)half * JPEG_BLOCK * sizeof(uint16_t));
    for (uint32_t r = 0; r < JPEG_MCU; ++r) {
        uint32_t sy = y0 + r < config->height ? y0 + r : config->height - 1;
        const uint8_t *row = config->pixels + config->stride * sy;
        uint16_t *cb_row = cb + (size_t)(r / 2) * half, *cr_row = cr + (size_t)(r / 2) * half;
        if (config->format == CLAW_JPEG_GRAY8) {
            for (uint32_t x = 0; x < width; ++x) {
                uint32_t sx = x < config->width ? x : config->width - 1;
                luma[(size_t)r * width + x] = row[sx];
                cb_row[x / 2] += 128;
                cr_row[x / 2] += 128;
            }
            continue;
        }
        for (uint32_t x = 0; x < width; ++x) {
            int red, green, blue;
            pixel_rgb(config, row, x < config->width ? x : config->width - 1, &red, &green, &blue);
            luma[(size_t)r * width + x] = (uint8_t)((19595 * red + 38470 * green + 7471 * blue + 32768) >> JPEG_RGB_SCALE_SHIFT);
            cb_row[x / 2] += (uint16_t)((-11059 * red - 21709 * green + 32768 * blue + JPEG_CHROMA_OFFSET) >> JPEG_RGB_SCALE_SHIFT);
            cr_row[x / 2] += (uint16_t)((32768 * red - 27439 * green - 5329 * blue + JPEG_CHROMA_OFFSET) >> JPEG_RGB_SCALE_SHIFT);
        }
    }
}

static void encode_strip(jpeg_encoder_t *enc, const uint8_t *luma, const uint16_t *cb, const uint16_t *cr)
{
    uint32_t width = enc->padded_width, half = width / 2;
    float block[JPEG_BLOCK_PIXELS];
    for (uint32_t mx = 0; mx < width && enc->error == ESP_OK; mx += JPEG_MCU) {
        for (int sub = 0; sub < 4; ++sub) {
            const uint8_t *origin = luma + (size_t)(sub / 2) * JPEG_BLOCK * width + mx + (sub % 2) * JPEG_BLOCK;
            for (int i = 0; i < JPEG_BLOCK_PIXELS; ++i) {
                block[i] = origin[(size_t)(i / JPEG_BLOCK) * width + i % JPEG_BLOCK] - JPEG_LEVEL_SHIFT;
            }
            encode_block(enc, block, JPEG_LUMA, &enc->dc_prev[0]);
        }
        for (int c = 0; c < 2; ++c) {
            const uint16_t *origin = (c ? cr : cb) + mx / 2;
            for (int i = 0; i < JPEG_BLOCK_PIXELS; ++i) {
                unsigned sum = origin[(size_t)(i / JPEG_BLOCK) * half + i % JPEG_BLOCK];
                block[i] = (float)((sum + 2) >> JPEG_CHROMA_SUM_SHIFT) - JPEG_LEVEL_SHIFT;
            }
            encode_block(enc, block, JPEG_CHROMA, &enc->dc_prev[1 + c]);
        }
    }
}

static esp_err_t encode(jpeg_encoder_t *enc, uint8_t *planes)
{
    const claw_jpeg_config_t *config = enc->config;
    uint32_t width = enc->padded_width;
    uint8_t *luma = planes;
    uint16_t *cb = (uint16_t *)(planes + (size_t)width * JPEG_MCU);
    uint16_t *cr = cb + (size_t)(width / 2) * JPEG_BLOCK;
    init_tables(enc, config->quality);
    write_headers(enc);
    for (uint32_t y = 0; y < config->height && enc->error == ESP_OK; y += JPEG_MCU) {
        if (config->cancelled && config->cancelled(config->ctx)) {
            return ESP_ERR_NOT_FINISHED;
        }
        load_strip(enc, y, luma, cb, cr);
        encode_strip(enc, luma, cb, cr);
    }
    if (enc->bit_count) {
        unsigned pad = 8 - enc->bit_count;
        put_bits(enc, (1U << pad) - 1, pad); // Pad the last byte with ones.
    }
    put_u16(enc, 0xffd9); // EOI
    flush_out(enc);
    return enc->error;
}

esp_err_t claw_jpeg_write(const claw_jpeg_config_t *config, size_t *bytes)
{
    if (bytes) {
        *bytes = 0;
    }
    if (!config || !bytes || !config->path || !config->pixels || !config->work_buffer || !config->width ||
            !config->height || config->width > JPEG_MAX_DIMENSION || config->height > JPEG_MAX_DIMENSION ||
            config->format < CLAW_JPEG_RGB565LE || config->format > CLAW_JPEG_RGBA8888 || !config->quality ||
            config->quality > 100 || config->work_capacity < claw_jpeg_work_bytes(config->width)) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((config->format == CLAW_JPEG_YUYV || config->format == CLAW_JPEG_UYVY) && (config->width & 1U) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t pixel_bytes = 3;
    if (config->format == CLAW_JPEG_GRAY8) {
        pixel_bytes = 1;
    } else if (config->format == CLAW_JPEG_RGBA8888) {
        pixel_bytes = 4;
    } else if (config->format == CLAW_JPEG_RGB565LE || config->format == CLAW_JPEG_RGB565BE ||
               config->format == CLAW_JPEG_YUYV || config->format == CLAW_JPEG_UYVY) {
        pixel_bytes = 2;
    }
    if (config->stride < (size_t)config->width * pixel_bytes || config->height > SIZE_MAX / config->stride) {
        return ESP_ERR_INVALID_ARG;
    }
    if (config->cancelled && config->cancelled(config->ctx)) {
        return ESP_ERR_NOT_FINISHED;
    }
    uint8_t *work = (uint8_t *)align_up((uintptr_t)config->work_buffer);
    jpeg_encoder_t *enc = (jpeg_encoder_t *)work;
    memset(enc, 0, sizeof(*enc));
    enc->config = config;
    enc->padded_width = padded_width(config->width);
    enc->file = claw_utils_file_create_exclusive(config->path);
    if (!enc->file) {
        return errno == EEXIST ? ESP_ERR_INVALID_STATE : ESP_FAIL;
    }
    esp_err_t err = encode(enc, work + align_up(sizeof(*enc)));
    if (err == ESP_OK && (fflush(enc->file) || fsync(fileno(enc->file)))) {
        err = ESP_FAIL;
    }
    if (fclose(enc->file) && err == ESP_OK) {
        err = ESP_FAIL;
    }
    if (err == ESP_OK && config->cancelled && config->cancelled(config->ctx)) {
        err = ESP_ERR_NOT_FINISHED;
    }
    if (err != ESP_OK) {
        unlink(config->path);
        return err;
    }
    *bytes = enc->total;
    return ESP_OK;
}
