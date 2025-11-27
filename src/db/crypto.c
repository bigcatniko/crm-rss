
#include "db/crypto.h"
#include "util/log.h"
#include "config.h"

#include <sodium.h>
#include <string.h>
#include <stdbool.h>

static struct {
    unsigned char key[crypto_secretbox_KEYBYTES];
    bool initialized;
} g_crypto_state = { .initialized = false };

static CrmError base64_encode(const unsigned char *input, size_t input_len,
                              char *output, size_t output_max,
                              size_t *output_len)
{
    CRM_ASSERT(input != NULL);
    CRM_ASSERT(output != NULL);
    CRM_ASSERT(output_len != NULL);

    size_t required = sodium_base64_encoded_len(input_len, sodium_base64_VARIANT_ORIGINAL);
    if (required > output_max) {
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    char *result = sodium_bin2base64(output, output_max, input, input_len,
                                     sodium_base64_VARIANT_ORIGINAL);
    if (result == NULL) {
        return CRM_ERR_CRYPTO;
    }

    *output_len = strlen(output);
    return CRM_OK;
}

static CrmError base64_decode(const char *input, size_t input_len,
                              unsigned char *output, size_t output_max,
                              size_t *output_len)
{
    CRM_ASSERT(input != NULL);
    CRM_ASSERT(output != NULL);
    CRM_ASSERT(output_len != NULL);

    size_t decoded_len;
    const char *end_ptr;

    int rc = sodium_base642bin(output, output_max, input, input_len,
                               NULL, &decoded_len, &end_ptr,
                               sodium_base64_VARIANT_ORIGINAL);
    if (rc != 0) {
        return CRM_ERR_CRYPTO;
    }

    *output_len = decoded_len;
    return CRM_OK;
}

CrmError db_crypto_init(const char *master_password)
{
    CRM_CHECK_NULL(master_password);

    if (g_crypto_state.initialized) {
        log_warn("Crypto already initialized, re-initializing");
        sodium_memzero(g_crypto_state.key, sizeof(g_crypto_state.key));
    }

    if (sodium_init() < 0) {
        log_error("Failed to initialize libsodium");
        return CRM_ERR_CRYPTO;
    }

    unsigned char salt[crypto_pwhash_SALTBYTES];

    const char *salt_source = CRM_CRYPTO_SALT;

    if (strcmp(CRM_CRYPTO_SALT, "CHANGE-THIS-IN-PRODUCTION-USE-RANDOM-32-BYTES") == 0) {
        log_warn("Using default crypto salt - CHANGE CRM_CRYPTO_SALT for production!");
    }

    memcpy(salt, salt_source, crypto_pwhash_SALTBYTES);

    int rc = crypto_pwhash(g_crypto_state.key, sizeof(g_crypto_state.key),
                          master_password, strlen(master_password),
                          salt,
                          crypto_pwhash_OPSLIMIT_INTERACTIVE,
                          crypto_pwhash_MEMLIMIT_INTERACTIVE,
                          crypto_pwhash_ALG_ARGON2ID13);

    if (rc != 0) {
        log_error("Key derivation failed (out of memory?)");
        return CRM_ERR_CRYPTO;
    }

    g_crypto_state.initialized = true;
    log_info("Database encryption initialized");
    return CRM_OK;
}

void db_crypto_shutdown(void)
{
    if (g_crypto_state.initialized) {
            sodium_memzero(g_crypto_state.key, sizeof(g_crypto_state.key));
        g_crypto_state.initialized = false;
        log_info("Encryption keys wiped from memory");
    }
}

bool db_crypto_is_enabled(void)
{
    return g_crypto_state.initialized;
}

static CrmError encode_ciphertext_base64(unsigned char *raw_data, size_t raw_len,
                                          char *output, size_t output_max,
                                          size_t *output_len)
{
    CRM_ASSERT(raw_data != NULL);
    CRM_ASSERT(output != NULL);
    CRM_ASSERT(output_len != NULL);

    CrmError err = base64_encode(raw_data, raw_len, output, output_max, output_len);

    sodium_memzero(raw_data, raw_len);

    return err;
}

static CrmError decode_ciphertext_base64(const char *input, size_t input_len,
                                          unsigned char *raw_out, size_t raw_max,
                                          size_t *raw_len_out,
                                          unsigned char *nonce_out)
{
    CRM_ASSERT(input != NULL);
    CRM_ASSERT(raw_out != NULL);
    CRM_ASSERT(raw_len_out != NULL);
    CRM_ASSERT(nonce_out != NULL);

    CrmError err = base64_decode(input, input_len, raw_out, raw_max, raw_len_out);
    if (err != CRM_OK) {
        return err;
    }

    if (*raw_len_out < crypto_secretbox_NONCEBYTES + crypto_secretbox_MACBYTES) {
        sodium_memzero(raw_out, raw_max);
        return CRM_ERR_CRYPTO;
    }

    memcpy(nonce_out, raw_out, crypto_secretbox_NONCEBYTES);
    return CRM_OK;
}

CrmError db_encrypt_field(const char *plaintext, size_t plaintext_len,
                          char *ciphertext_out, size_t ciphertext_max,
                          size_t *ciphertext_len_out)
{
    CRM_ASSERT(plaintext != NULL);
    CRM_ASSERT(ciphertext_out != NULL);
    CRM_ASSERT(ciphertext_len_out != NULL);

    if (!g_crypto_state.initialized) {
        log_error("Encryption not initialized");
        return CRM_ERR_CRYPTO;
    }

    unsigned char nonce[crypto_secretbox_NONCEBYTES];


    size_t ciphertext_raw_len = crypto_secretbox_NONCEBYTES +
                                crypto_secretbox_MACBYTES + plaintext_len;

    size_t base64_required = sodium_base64_encoded_len(ciphertext_raw_len,
                                                       sodium_base64_VARIANT_ORIGINAL);
    if (base64_required > ciphertext_max) {
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    unsigned char ciphertext_raw[1024];
    if (ciphertext_raw_len > sizeof(ciphertext_raw)) {
        log_error("Plaintext too large for encryption (max %zu bytes)",
                  sizeof(ciphertext_raw) - crypto_secretbox_NONCEBYTES -
                  crypto_secretbox_MACBYTES);
        return CRM_ERR_OVERFLOW;
    }

    randombytes_buf(nonce, sizeof(nonce));

    int rc = crypto_secretbox_easy(ciphertext_raw + crypto_secretbox_NONCEBYTES,
                                   (const unsigned char *)plaintext, plaintext_len,
                                   nonce, g_crypto_state.key);
    if (rc != 0) {
        log_error("Encryption failed");
        sodium_memzero(nonce, sizeof(nonce));
        return CRM_ERR_CRYPTO;
    }

    memcpy(ciphertext_raw, nonce, crypto_secretbox_NONCEBYTES);
    sodium_memzero(nonce, sizeof(nonce));

    return encode_ciphertext_base64(ciphertext_raw, ciphertext_raw_len,
                                    ciphertext_out, ciphertext_max,
                                    ciphertext_len_out);
}

CrmError db_decrypt_field(const char *ciphertext, size_t ciphertext_len,
                          char *plaintext_out, size_t plaintext_max,
                          size_t *plaintext_len_out)
{
    CRM_ASSERT(ciphertext != NULL);
    CRM_ASSERT(plaintext_out != NULL);
    CRM_ASSERT(plaintext_len_out != NULL);

    if (!g_crypto_state.initialized) {
        log_error("Encryption not initialized");
        return CRM_ERR_CRYPTO;
    }

    unsigned char ciphertext_raw[1024];
    unsigned char nonce[crypto_secretbox_NONCEBYTES];
    size_t ciphertext_raw_len;

    CrmError err = decode_ciphertext_base64(ciphertext, ciphertext_len,
                                             ciphertext_raw, sizeof(ciphertext_raw),
                                             &ciphertext_raw_len, nonce);
    if (err != CRM_OK) {
        log_error("Base64 decode failed");
        return err;
    }

    size_t plaintext_len = ciphertext_raw_len - crypto_secretbox_NONCEBYTES -
                           crypto_secretbox_MACBYTES;

    if (plaintext_len >= plaintext_max) {
        sodium_memzero(ciphertext_raw, sizeof(ciphertext_raw));
        sodium_memzero(nonce, sizeof(nonce));
        return CRM_ERR_BUFFER_TOO_SMALL;
    }

    int rc = crypto_secretbox_open_easy((unsigned char *)plaintext_out,
                                        ciphertext_raw + crypto_secretbox_NONCEBYTES,
                                        ciphertext_raw_len - crypto_secretbox_NONCEBYTES,
                                        nonce, g_crypto_state.key);

    sodium_memzero(ciphertext_raw, sizeof(ciphertext_raw));
    sodium_memzero(nonce, sizeof(nonce));

    if (rc != 0) {
        log_error("Decryption failed (wrong key or corrupted data)");
        return CRM_ERR_CRYPTO;
    }

    plaintext_out[plaintext_len] = '\0';
    *plaintext_len_out = plaintext_len;

    return CRM_OK;
}
