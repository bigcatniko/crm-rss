#ifndef CRM_AUTH_PASSWORD_H
#define CRM_AUTH_PASSWORD_H

/*
 * LifeCRM - Password Hashing Module
 *
 * Uses SHA-256 + random salt for password hashing.
 * Appropriate for personal CRM use case where SHA-256 has never been broken
 * and unique salts provide sufficient security.
 *
 * Security Design:
 * - 16-byte random salt (RAND_bytes)
 * - Single SHA-256(salt || password)
 * - Constant-time comparison (CRYPTO_memcmp)
 * - Storage format: "base64(salt):base64(hash)"
 *
 * NASA Rule Compliance:
 * - Rule 3: Caller provides output buffers (no malloc)
 * - Rule 5: All pointer params checked with assertions
 * - Rule 7: All crypto function returns checked
 */

#include "core/error.h"
#include <stdbool.h>
#include <stddef.h>

/* Constants for buffer sizing */
#define CRM_PASSWORD_SALT_BYTES 16        /* 16 bytes random salt */
#define CRM_PASSWORD_HASH_BYTES 32        /* SHA-256 output is 32 bytes */

/* Base64 encoding: ceil(n * 4/3) + padding + null terminator */
#define CRM_PASSWORD_SALT_B64_LEN 32      /* 16 bytes -> 24 base64 + margin */
#define CRM_PASSWORD_HASH_B64_LEN 64      /* 32 bytes -> 44 base64 + margin */

/* Combined format: "salt:hash\0" */
#define CRM_PASSWORD_STORED_LEN 128       /* salt:hash with safety margin */

/*
 * Hash password using SHA-256 + random salt.
 * NASA Rule 3: Output buffers pre-allocated by caller.
 *
 * Security: Generates 16-byte random salt via RAND_bytes, computes
 * SHA-256(salt || password). Returns base64-encoded salt and hash.
 *
 * @param password Plain text password (null-terminated)
 * @param salt_out Output buffer for base64-encoded salt (>= 32 bytes)
 * @param salt_len Salt buffer length
 * @param hash_out Output buffer for base64-encoded hash (>= 64 bytes)
 * @param hash_len Hash buffer length
 * @return CRM_OK on success, CRM_ERR_INVALID_ARG if buffers too small,
 *         CRM_ERR_INTERNAL if crypto operation fails
 *
 * @pre password != NULL && salt_out != NULL && hash_out != NULL
 * @post on CRM_OK: salt_out and hash_out contain valid base64 strings
 */
CrmError password_hash(const char *password,
                       char *salt_out, size_t salt_len,
                       char *hash_out, size_t hash_len);

/*
 * Verify password against stored hash.
 * Uses constant-time comparison to prevent timing attacks.
 *
 * Security: Recomputes SHA-256(salt || password) and uses CRYPTO_memcmp
 * for timing-safe comparison.
 *
 * @param password Plain text password to verify (null-terminated)
 * @param salt Stored base64-encoded salt
 * @param hash Stored base64-encoded hash
 * @param out_valid Output: true if password matches, false otherwise
 * @return CRM_OK on success (check out_valid for match result),
 *         CRM_ERR_INVALID_ARG if params invalid,
 *         CRM_ERR_PARSE_FAILED if base64 decode fails,
 *         CRM_ERR_INTERNAL if crypto operation fails
 *
 * @pre password != NULL && salt != NULL && hash != NULL && out_valid != NULL
 * @post on CRM_OK: out_valid contains comparison result
 */
CrmError password_verify(const char *password,
                         const char *salt,
                         const char *hash,
                         bool *out_valid);

#endif /* CRM_AUTH_PASSWORD_H */
