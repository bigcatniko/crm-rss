
#include "password.h"
#include "core/error.h"
#include "config.h"

#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/crypto.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>

static const char BASE64_TABLE[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static CrmError base64_encode(const unsigned char *src, size_t src_len,
                              char *dst, size_t dst_len) {
    CRM_ASSERT(src != NULL);
    CRM_ASSERT(dst != NULL);


    size_t required = ((src_len + 2) / 3) * 4 + 1;
    if (dst_len < required) {
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    size_t i = 0;
    size_t j = 0;


    for (i = 0; i + 2 < src_len; i += 3) {
        unsigned int triple = (src[i] << 16) | (src[i + 1] << 8) | src[i + 2];
        dst[j++] = BASE64_TABLE[(triple >> 18) & 0x3F];
        dst[j++] = BASE64_TABLE[(triple >> 12) & 0x3F];
        dst[j++] = BASE64_TABLE[(triple >> 6) & 0x3F];
        dst[j++] = BASE64_TABLE[triple & 0x3F];
    }


    if (i < src_len) {
        unsigned int triple = src[i] << 16;
        if (i + 1 < src_len) {
            triple |= src[i + 1] << 8;
        }

        dst[j++] = BASE64_TABLE[(triple >> 18) & 0x3F];
        dst[j++] = BASE64_TABLE[(triple >> 12) & 0x3F];
        dst[j++] = (i + 1 < src_len) ? BASE64_TABLE[(triple >> 6) & 0x3F] : '=';
        dst[j++] = '=';
    }

    dst[j] = '\0';
    return CRM_OK;
}

static int base64_decode_char(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    if (c == '=') return -1;
    return -1;
}

static CrmError base64_decode(const char *src, unsigned char *dst,
                              size_t dst_len, size_t *out_written) {
    CRM_ASSERT(src != NULL);
    CRM_ASSERT(dst != NULL);
    CRM_ASSERT(out_written != NULL);

    size_t src_len = strlen(src);
    if (src_len == 0 || (src_len % 4) != 0) {
        return CRM_ERR_PARSE_FAILED;
    }


    size_t padding = 0;
    if (src[src_len - 1] == '=') padding++;
    if (src_len > 1 && src[src_len - 2] == '=') padding++;


    size_t expected_output = (src_len * 3) / 4 - padding;

    if (dst_len < expected_output) {
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    size_t i = 0;
    size_t j = 0;
    int values[4];


    for (i = 0; i + 3 < src_len; i += 4) {

        values[0] = base64_decode_char(src[i]);
        values[1] = base64_decode_char(src[i + 1]);
        values[2] = base64_decode_char(src[i + 2]);
        values[3] = base64_decode_char(src[i + 3]);

        if (values[0] < 0 || values[1] < 0) {
            return CRM_ERR_PARSE_FAILED;
        }


        dst[j++] = (unsigned char)((values[0] << 2) | (values[1] >> 4));


        if (values[2] >= 0) {
            dst[j++] = (unsigned char)((values[1] << 4) | (values[2] >> 2));
        }


        if (values[3] >= 0) {
            dst[j++] = (unsigned char)((values[2] << 6) | values[3]);
        }
    }

    *out_written = j;
    return CRM_OK;
}

CrmError password_hash(const char *password,
                       char *salt_out, size_t salt_len,
                       char *hash_out, size_t hash_len) {
    CRM_ASSERT(password != NULL);
    CRM_ASSERT(salt_out != NULL);
    CRM_ASSERT(hash_out != NULL);


    if (salt_len < CRM_PASSWORD_SALT_B64_LEN) {
        return CRM_ERR_BUFFER_TOO_SMALL;
    }
    if (hash_len < CRM_PASSWORD_HASH_B64_LEN) {
        return CRM_ERR_BUFFER_TOO_SMALL;
    }


    unsigned char salt[CRM_PASSWORD_SALT_BYTES];
    if (RAND_bytes(salt, sizeof(salt)) != 1) {
        return CRM_ERR_INTERNAL;
    }


    unsigned char hash[CRM_PASSWORD_HASH_BYTES];
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (ctx == NULL) {
        return CRM_ERR_INTERNAL;
    }

    if (EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) != 1 ||
        EVP_DigestUpdate(ctx, salt, sizeof(salt)) != 1 ||
        EVP_DigestUpdate(ctx, password, strlen(password)) != 1 ||
        EVP_DigestFinal_ex(ctx, hash, NULL) != 1) {
        EVP_MD_CTX_free(ctx);
        return CRM_ERR_INTERNAL;
    }

    EVP_MD_CTX_free(ctx);


    CRM_CHECK(base64_encode(salt, sizeof(salt), salt_out, salt_len));
    CRM_CHECK(base64_encode(hash, sizeof(hash), hash_out, hash_len));


    OPENSSL_cleanse(salt, sizeof(salt));
    OPENSSL_cleanse(hash, sizeof(hash));

    return CRM_OK;
}

CrmError password_verify(const char *password,
                         const char *salt_b64,
                         const char *hash_b64,
                         bool *out_valid) {
    CRM_ASSERT(password != NULL);
    CRM_ASSERT(salt_b64 != NULL);
    CRM_ASSERT(hash_b64 != NULL);
    CRM_ASSERT(out_valid != NULL);

    *out_valid = false;


    unsigned char salt[CRM_PASSWORD_SALT_BYTES];
    size_t salt_decoded_len = 0;
    CRM_CHECK(base64_decode(salt_b64, salt, sizeof(salt), &salt_decoded_len));

    if (salt_decoded_len != CRM_PASSWORD_SALT_BYTES) {
        return CRM_ERR_INVALID_ARG;
    }


    unsigned char hash_expected[CRM_PASSWORD_HASH_BYTES];
    size_t hash_decoded_len = 0;
    CRM_CHECK(base64_decode(hash_b64, hash_expected, sizeof(hash_expected),
                           &hash_decoded_len));

    if (hash_decoded_len != CRM_PASSWORD_HASH_BYTES) {
        return CRM_ERR_INVALID_ARG;
    }


    unsigned char hash_computed[CRM_PASSWORD_HASH_BYTES];
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (ctx == NULL) {
        return CRM_ERR_INTERNAL;
    }

    if (EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) != 1 ||
        EVP_DigestUpdate(ctx, salt, sizeof(salt)) != 1 ||
        EVP_DigestUpdate(ctx, password, strlen(password)) != 1 ||
        EVP_DigestFinal_ex(ctx, hash_computed, NULL) != 1) {
        EVP_MD_CTX_free(ctx);
        return CRM_ERR_INTERNAL;
    }

    EVP_MD_CTX_free(ctx);


    *out_valid = (CRYPTO_memcmp(hash_computed, hash_expected,
                                 CRM_PASSWORD_HASH_BYTES) == 0);


    OPENSSL_cleanse(salt, sizeof(salt));
    OPENSSL_cleanse(hash_expected, sizeof(hash_expected));
    OPENSSL_cleanse(hash_computed, sizeof(hash_computed));

    return CRM_OK;
}
