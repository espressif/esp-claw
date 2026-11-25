/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "storage_text.h"
#include <string.h>
#include "lauxlib.h"
#ifdef ESP_PLATFORM
#include "psa/crypto.h"
struct storage_sha_t {
    psa_hash_operation_t operation;
};
#else
#include <openssl/evp.h>
struct storage_sha_t {
    EVP_MD_CTX *operation;
};
#endif

static int storage_sha_close(lua_State *L)
{
    storage_sha_handle_t hash = lua_touserdata(L, 1);
#ifdef ESP_PLATFORM
    psa_hash_abort(&hash->operation);
#else
    EVP_MD_CTX_free(hash->operation);
    hash->operation = NULL;
#endif
    return 0;
}

storage_sha_handle_t storage_sha_new(lua_State *L)
{
    if (luaL_newmetatable(L, "storage.sha256")) {
        lua_pushcfunction(L, storage_sha_close);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, storage_sha_close);
        lua_setfield(L, -2, "__close");
    }
    storage_sha_handle_t hash = lua_newuserdata(L, sizeof(*hash));
    memset(hash, 0, sizeof(*hash));
    lua_pushvalue(L, -2);
    lua_setmetatable(L, -2);
    lua_remove(L, -2);
    lua_toclose(L, -1);
#ifndef ESP_PLATFORM
    hash->operation = EVP_MD_CTX_new();
    if (!hash->operation) {
        luaL_error(L, "SHA256 allocation failed");
    }
#endif
    return hash;
}

bool storage_sha_reset(storage_sha_handle_t hash)
{
#ifdef ESP_PLATFORM
    psa_hash_abort(&hash->operation);
    return psa_crypto_init() == PSA_SUCCESS
           && psa_hash_setup(&hash->operation, PSA_ALG_SHA_256) == PSA_SUCCESS;
#else
    return EVP_DigestInit_ex(hash->operation, EVP_sha256(), NULL) == 1;
#endif
}

bool storage_sha_update(storage_sha_handle_t hash, const void *bytes, size_t length)
{
#ifdef ESP_PLATFORM
    return psa_hash_update(&hash->operation, bytes, length) == PSA_SUCCESS;
#else
    return EVP_DigestUpdate(hash->operation, bytes, length) == 1;
#endif
}

bool storage_sha_finish(storage_sha_handle_t hash, char output[STORAGE_TEXT_SHA_SIZE])
{
    unsigned char digest[32];
#ifdef ESP_PLATFORM
    size_t length = 0;
    if (psa_hash_finish(&hash->operation, digest, sizeof(digest), &length) != PSA_SUCCESS
            || length != sizeof(digest)) {
        return false;
    }
#else
    unsigned length = 0;
    if (EVP_DigestFinal_ex(hash->operation, digest, &length) != 1 || length != sizeof(digest)) {
        return false;
    }
#endif
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(digest); ++i) {
        output[i * 2] = hex[digest[i] >> 4];
        output[i * 2 + 1] = hex[digest[i] & 15];
    }
    output[64] = '\0';
    return true;
}
