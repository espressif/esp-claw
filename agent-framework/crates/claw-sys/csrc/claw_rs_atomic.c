/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Atomic libcalls for ESP32-S3 builds without PSRAM.
 *
 * The ESP32-S3 Rust archives are built with `-C target-feature=-s32c1i`, so
 * every atomic is an `__atomic_*_N` call. With PSRAM, ESP-IDF provides these
 * calls through CONFIG_STDATOMIC_S32C1I_SPIRAM_WORKAROUND. Without PSRAM all
 * memory is internal, where S32C1I is always safe, so the calls map directly
 * to the hardware atomics GCC emits for this file.
 *
 * GCC treats a C function named like a libcall as the builtin itself, so the
 * implementations use private names and only the exported symbol is aliased.
 */
#include <stdbool.h>
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32S3 && !CONFIG_SPIRAM

#define CLAW_RS_ATOMIC_EXPORT(name, impl) \
    __asm__(".global " #name "\n.type " #name ", @function\n.set " #name ", " #impl);

#define CLAW_RS_ATOMIC_LOAD(n, type) \
__attribute__((used)) static type claw_rs_atomic_load_ ## n(const volatile void *ptr, int memorder) \
{ \
    return __atomic_load_n((const volatile type *)ptr, memorder); \
} \
CLAW_RS_ATOMIC_EXPORT(__atomic_load_ ## n, claw_rs_atomic_load_ ## n)

#define CLAW_RS_ATOMIC_STORE(n, type) \
__attribute__((used)) static void claw_rs_atomic_store_ ## n(volatile void *ptr, type value, int memorder) \
{ \
    __atomic_store_n((volatile type *)ptr, value, memorder); \
} \
CLAW_RS_ATOMIC_EXPORT(__atomic_store_ ## n, claw_rs_atomic_store_ ## n)

#define CLAW_RS_ATOMIC_EXCHANGE(n, type) \
__attribute__((used)) static type claw_rs_atomic_exchange_ ## n(volatile void *ptr, type value, int memorder) \
{ \
    return __atomic_exchange_n((volatile type *)ptr, value, memorder); \
} \
CLAW_RS_ATOMIC_EXPORT(__atomic_exchange_ ## n, claw_rs_atomic_exchange_ ## n)

#define CLAW_RS_ATOMIC_CMP_EXCHANGE(n, type) \
__attribute__((used)) static bool claw_rs_atomic_compare_exchange_ ## n(volatile void *ptr, void *expected, type desired, bool weak, int success, int failure) \
{ \
    return __atomic_compare_exchange_n((volatile type *)ptr, (type *)expected, desired, weak, success, failure); \
} \
CLAW_RS_ATOMIC_EXPORT(__atomic_compare_exchange_ ## n, claw_rs_atomic_compare_exchange_ ## n)

#define CLAW_RS_ATOMIC_FETCH_OP(n, type, op) \
__attribute__((used)) static type claw_rs_atomic_fetch_ ## op ## _ ## n(volatile void *ptr, type value, int memorder) \
{ \
    return __atomic_fetch_ ## op((volatile type *)ptr, value, memorder); \
} \
CLAW_RS_ATOMIC_EXPORT(__atomic_fetch_ ## op ## _ ## n, claw_rs_atomic_fetch_ ## op ## _ ## n)

#define CLAW_RS_ATOMIC_FUNCTIONS(n, type) \
    CLAW_RS_ATOMIC_LOAD(n, type) \
    CLAW_RS_ATOMIC_STORE(n, type) \
    CLAW_RS_ATOMIC_EXCHANGE(n, type) \
    CLAW_RS_ATOMIC_CMP_EXCHANGE(n, type) \
    CLAW_RS_ATOMIC_FETCH_OP(n, type, add) \
    CLAW_RS_ATOMIC_FETCH_OP(n, type, sub) \
    CLAW_RS_ATOMIC_FETCH_OP(n, type, and) \
    CLAW_RS_ATOMIC_FETCH_OP(n, type, or) \
    CLAW_RS_ATOMIC_FETCH_OP(n, type, xor) \
    CLAW_RS_ATOMIC_FETCH_OP(n, type, nand)

CLAW_RS_ATOMIC_FUNCTIONS(1, unsigned char)
CLAW_RS_ATOMIC_FUNCTIONS(2, short unsigned int)
CLAW_RS_ATOMIC_FUNCTIONS(4, unsigned int)

#endif /* CONFIG_IDF_TARGET_ESP32S3 && !CONFIG_SPIRAM */
