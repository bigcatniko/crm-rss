#ifndef CRM_DB_CRYPTO_H
#define CRM_DB_CRYPTO_H

/*
 * LifeCRM - Field-Level Encryption
 *
 * Authenticated encryption for sensitive database fields using libsodium.
 * Uses XSalsa20-Poly1305 (crypto_secretbox) with random nonces.
 *
 * NASA Rule 7: All crypto operations checked.
 * NASA Rule 3: Caller provides all buffers.
 * NASA Rule 5: Assertions on all parameters.
 *
 * Security Properties:
 * - Authenticated encryption (protects against tampering)
 * - Unique nonce per encryption (protects against replay)
 * - Key derivation using Argon2id (resistant to brute-force)
 * - Secure memory wiping on shutdown
 */

#include "core/error.h"
#include <stddef.h>
#include <stdbool.h>

/*
 * Initialize encryption with master password.
 * Derives encryption key using Argon2id from password.
 * Call once at startup before any encryption/decryption.
 *
 * NASA Rule 7: Check return value.
 *
 * @param master_password Master password for key derivation (not NULL)
 * @return CRM_OK on success, CRM_ERR_CRYPTO on failure
 *
 * @pre master_password != NULL
 * @post Encryption system ready for use
 */
CrmError db_crypto_init(const char *master_password);

/*
 * Shutdown and securely wipe encryption keys from memory.
 * Call at application shutdown.
 *
 * @post All cryptographic keys wiped from memory
 */
void db_crypto_shutdown(void);

/*
 * Encrypt plaintext field value.
 *
 * Output is base64-encoded ciphertext suitable for storage in TEXT column.
 * Ciphertext format: base64(nonce || encrypted_data || mac)
 *
 * NASA Rule 2: Fixed buffer sizes (caller allocates).
 * NASA Rule 3: Caller provides output buffer.
 * NASA Rule 5: Assert on all params.
 *
 * @param plaintext Data to encrypt (not NULL)
 * @param plaintext_len Length of plaintext in bytes
 * @param ciphertext_out Output buffer for base64 ciphertext (not NULL)
 * @param ciphertext_max Maximum size of output buffer (must be >= plaintext_len + 64)
 * @param ciphertext_len_out Actual length of ciphertext written (not NULL)
 * @return CRM_OK on success, CRM_ERR_BUFFER_TOO_SMALL if output too small,
 *         CRM_ERR_CRYPTO on encryption failure
 *
 * @pre plaintext != NULL
 * @pre ciphertext_out != NULL
 * @pre ciphertext_len_out != NULL
 * @pre ciphertext_max >= plaintext_len + 64
 * @pre db_crypto_init() called successfully
 */
CrmError db_encrypt_field(const char *plaintext, size_t plaintext_len,
                          char *ciphertext_out, size_t ciphertext_max,
                          size_t *ciphertext_len_out);

/*
 * Decrypt ciphertext field value.
 *
 * Input is base64-encoded ciphertext from TEXT column.
 * Verifies authentication tag (MAC) before decryption.
 *
 * @param ciphertext Encrypted data in base64 format (not NULL)
 * @param ciphertext_len Length of ciphertext in bytes
 * @param plaintext_out Output buffer for decrypted plaintext (not NULL)
 * @param plaintext_max Maximum size of output buffer
 * @param plaintext_len_out Actual length of plaintext written (not NULL)
 * @return CRM_OK on success, CRM_ERR_BUFFER_TOO_SMALL if output too small,
 *         CRM_ERR_CRYPTO on decryption/authentication failure
 *
 * @pre ciphertext != NULL
 * @pre plaintext_out != NULL
 * @pre plaintext_len_out != NULL
 * @pre db_crypto_init() called successfully
 */
CrmError db_decrypt_field(const char *ciphertext, size_t ciphertext_len,
                          char *plaintext_out, size_t plaintext_max,
                          size_t *plaintext_len_out);

/*
 * Check if encryption is enabled.
 *
 * @return true if db_crypto_init() was called successfully, false otherwise
 */
bool db_crypto_is_enabled(void);

#endif /* CRM_DB_CRYPTO_H */
