/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_runner.h"
#include "claw_utils_font.h"
#include "unity.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <utime.h>

#define FONT_TEST_PATH_MAX 128
#define FONT_TEST_OVERFLOW_SLOTS 5

static void write_bytes(const char *path, const char *data, size_t len)
{
    FILE *fp = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(fp);
    if (len > 0) {
        TEST_ASSERT_EQUAL(len, fwrite(data, 1, len, fp));
    }
    TEST_ASSERT_EQUAL(0, fclose(fp));
}

TEST_CASE("font acquire shares cached bytes for normalized paths", "[claw_utils][font]")
{
    const char *root = claw_test_runner_root();
    char path_a[FONT_TEST_PATH_MAX];
    char path_a_norm[FONT_TEST_PATH_MAX];
    char path_b[FONT_TEST_PATH_MAX];
    TEST_ASSERT_TRUE(snprintf(path_a, sizeof(path_a), "%s/a.ttf", root) < (int)sizeof(path_a));
    TEST_ASSERT_TRUE(snprintf(path_a_norm, sizeof(path_a_norm), "%s//./a.ttf", root) < (int)sizeof(path_a_norm));
    TEST_ASSERT_TRUE(snprintf(path_b, sizeof(path_b), "%s/b.ttf", root) < (int)sizeof(path_b));

    static const char payload_a[] = "FONT_A_SHARED";
    static const char payload_b[] = "FONT_B_PRIVATE";
    write_bytes(path_a, payload_a, sizeof(payload_a));
    write_bytes(path_b, payload_b, sizeof(payload_b));

    claw_utils_font_t a1 = {0}, a2 = {0}, b = {0};
    esp_err_t ea1 = claw_utils_font_acquire(path_a, &a1);
    esp_err_t ea2 = claw_utils_font_acquire(path_a_norm, &a2);
    esp_err_t eb = claw_utils_font_acquire(path_b, &b);

    bool same_a = (ea1 == ESP_OK && ea2 == ESP_OK && a1.bytes == a2.bytes &&
                   a1.size == sizeof(payload_a) && a2.size == sizeof(payload_a));
    bool distinct_b = (ea1 == ESP_OK && eb == ESP_OK && a1.bytes != b.bytes &&
                       b.size == sizeof(payload_b) && memcmp(b.bytes, payload_b, sizeof(payload_b)) == 0);

    claw_utils_font_release(&a1);
    bool a2_valid = (ea2 == ESP_OK && a2.bytes != NULL && memcmp(a2.bytes, payload_a, sizeof(payload_a)) == 0);
    claw_utils_font_release(&a2);
    claw_utils_font_release(&a2);
    claw_utils_font_release(NULL);
    claw_utils_font_release(&b);

    TEST_ASSERT_EQUAL(ESP_OK, ea1);
    TEST_ASSERT_EQUAL(ESP_OK, ea2);
    TEST_ASSERT_EQUAL(ESP_OK, eb);
    TEST_ASSERT_TRUE(same_a);
    TEST_ASSERT_TRUE(distinct_b);
    TEST_ASSERT_TRUE(a2_valid);
}

TEST_CASE("font acquire detects overwritten files and rejects invalid inputs", "[claw_utils][font]")
{
    const char *root = claw_test_runner_root();
    char path[FONT_TEST_PATH_MAX];
    char trailing[FONT_TEST_PATH_MAX];
    char missing[FONT_TEST_PATH_MAX];
    char empty[FONT_TEST_PATH_MAX];
    char escape[FONT_TEST_PATH_MAX];
    TEST_ASSERT_TRUE(snprintf(path, sizeof(path), "%s/f.ttf", root) < (int)sizeof(path));
    TEST_ASSERT_TRUE(snprintf(trailing, sizeof(trailing), "%s/f.ttf/", root) < (int)sizeof(trailing));
    TEST_ASSERT_TRUE(snprintf(missing, sizeof(missing), "%s/m.ttf", root) < (int)sizeof(missing));
    TEST_ASSERT_TRUE(snprintf(empty, sizeof(empty), "%s/e.ttf", root) < (int)sizeof(empty));
    TEST_ASSERT_TRUE(snprintf(escape, sizeof(escape), "%s/x/../f.ttf", root) < (int)sizeof(escape));

    static const char v1[] = "FONT_V1";
    static const char v2[] = "FONT_V2";
    static const char v3[] = "FONT_V3_LONGER";
    write_bytes(path, v1, sizeof(v1));
    write_bytes(empty, "", 0);

    struct stat st_before;
    TEST_ASSERT_EQUAL(0, stat(path, &st_before));

    claw_utils_font_t f1 = {0}, f2 = {0}, f3 = {0}, tmp = {0};
    esp_err_t e1 = claw_utils_font_acquire(path, &f1);

    /* Same-size overwrite with a bumped mtime must miss the old cache entry. */
    write_bytes(path, v2, sizeof(v2));
    struct utimbuf times = {
        .actime = st_before.st_atime + 2,
        .modtime = st_before.st_mtime + 2,
    };
    TEST_ASSERT_EQUAL(0, utime(path, &times));
    esp_err_t e2 = claw_utils_font_acquire(path, &f2);

    /* Size-changing overwrite while old handles are active must also load fresh bytes. */
    write_bytes(path, v3, sizeof(v3));
    esp_err_t e3 = claw_utils_font_acquire(path, &f3);

    bool distinct = (e1 == ESP_OK && e2 == ESP_OK && e3 == ESP_OK &&
                     f1.bytes != f2.bytes && f1.bytes != f3.bytes && f2.bytes != f3.bytes);
    bool contents_ok = (e1 == ESP_OK && e2 == ESP_OK && e3 == ESP_OK &&
                        f1.size == sizeof(v1) && memcmp(f1.bytes, v1, sizeof(v1)) == 0 &&
                        f2.size == sizeof(v2) && memcmp(f2.bytes, v2, sizeof(v2)) == 0 &&
                        f3.size == sizeof(v3) && memcmp(f3.bytes, v3, sizeof(v3)) == 0);

    claw_utils_font_release(&f1);
    claw_utils_font_release(&f2);
    claw_utils_font_release(&f3);

    /* Exceeding cache slot capacity must still succeed via uncached buffers. */
    claw_utils_font_t extra[FONT_TEST_OVERFLOW_SLOTS] = {0};
    bool overflow_ok = true;
    for (int i = 0; i < FONT_TEST_OVERFLOW_SLOTS; ++i) {
        char slot_path[FONT_TEST_PATH_MAX];
        char slot_data[16];
        int pn = snprintf(slot_path, sizeof(slot_path), "%s/slot_%d.ttf", root, i);
        int dn = snprintf(slot_data, sizeof(slot_data), "SLOT_%d_DATA", i);
        write_bytes(slot_path, slot_data, (size_t)dn);
        if (pn >= (int)sizeof(slot_path) || claw_utils_font_acquire(slot_path, &extra[i]) != ESP_OK ||
                extra[i].size != (size_t)dn || memcmp(extra[i].bytes, slot_data, (size_t)dn) != 0) {
            overflow_ok = false;
        }
    }
    for (int i = 0; i < FONT_TEST_OVERFLOW_SLOTS; ++i) {
        claw_utils_font_release(&extra[i]);
    }

    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, claw_utils_font_acquire(missing, &tmp));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_utils_font_acquire(NULL, &tmp));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_utils_font_acquire("", &tmp));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_utils_font_acquire("/", &tmp));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_utils_font_acquire(root, &tmp));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_utils_font_acquire(trailing, &tmp));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_utils_font_acquire(path, NULL));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, claw_utils_font_acquire(escape, &tmp));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_SIZE, claw_utils_font_acquire(empty, &tmp));

    TEST_ASSERT_EQUAL(ESP_OK, e1);
    TEST_ASSERT_EQUAL(ESP_OK, e2);
    TEST_ASSERT_EQUAL(ESP_OK, e3);
    TEST_ASSERT_TRUE(distinct);
    TEST_ASSERT_TRUE(contents_ok);
    TEST_ASSERT_TRUE(overflow_ok);
}
