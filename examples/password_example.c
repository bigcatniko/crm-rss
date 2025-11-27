/*
 * LifeCRM - Password Hashing Example
 *
 * Demonstrates usage of the password hashing module.
 *
 * Build:
 *   gcc -std=c11 -I include -I src examples/password_example.c \
 *       src/auth/password.c src/core/error.c -lsodium -o password_example
 *
 * Run:
 *   ./password_example
 */

#include "auth/password.h"
#include "config.h"
#include <stdio.h>
#include <string.h>

int main(void) {
    CrmError err;

    /* Example 1: Hash a password */
    printf("=== Example 1: Hashing a password ===\n");

    const char *password = "SecurePassword123!";
    char salt[CRM_PASSWORD_SALT_LEN];
    char hash[CRM_PASSWORD_HASH_LEN];

    err = password_hash(password, salt, sizeof(salt), hash, sizeof(hash));
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to hash password: %s\n", crm_error_str(err));
        return 1;
    }

    printf("Password: %s\n", password);
    printf("Salt (base64): %s\n", salt);
    printf("Hash (base64): %s\n", hash);
    printf("\n");

    /* Example 2: Verify correct password */
    printf("=== Example 2: Verifying correct password ===\n");

    bool valid = false;
    err = password_verify(password, salt, hash, &valid);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to verify password: %s\n", crm_error_str(err));
        return 1;
    }

    printf("Verification result: %s\n", valid ? "PASS" : "FAIL");
    printf("\n");

    /* Example 3: Verify incorrect password */
    printf("=== Example 3: Verifying incorrect password ===\n");

    const char *wrong_password = "WrongPassword";
    err = password_verify(wrong_password, salt, hash, &valid);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to verify password: %s\n", crm_error_str(err));
        return 1;
    }

    printf("Verification result: %s\n", valid ? "PASS (unexpected!)" : "FAIL (expected)");
    printf("\n");

    /* Example 4: Hash another password to show different salts */
    printf("=== Example 4: Hashing same password again (different salt) ===\n");

    char salt2[CRM_PASSWORD_SALT_LEN];
    char hash2[CRM_PASSWORD_HASH_LEN];

    err = password_hash(password, salt2, sizeof(salt2), hash2, sizeof(hash2));
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to hash password: %s\n", crm_error_str(err));
        return 1;
    }

    printf("First salt:  %s\n", salt);
    printf("Second salt: %s\n", salt2);
    printf("First hash:  %s\n", hash);
    printf("Second hash: %s\n", hash2);
    printf("Salts match: %s\n", strcmp(salt, salt2) == 0 ? "YES (bad!)" : "NO (good)");
    printf("Hashes match: %s\n", strcmp(hash, hash2) == 0 ? "YES (bad!)" : "NO (good)");
    printf("\n");

    /* Example 5: Buffer size validation */
    printf("=== Example 5: Buffer size validation ===\n");

    char small_buffer[10];
    err = password_hash(password, small_buffer, sizeof(small_buffer),
                        hash, sizeof(hash));
    if (err == CRM_ERR_BUFFER_TOO_SMALL) {
        printf("Buffer too small error detected correctly\n");
    } else {
        fprintf(stderr, "Expected CRM_ERR_BUFFER_TOO_SMALL, got %s\n",
                crm_error_str(err));
        return 1;
    }

    printf("\n=== All examples completed successfully ===\n");
    return 0;
}
