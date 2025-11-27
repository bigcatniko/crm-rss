#ifndef CRM_CORE_SESSION_H
#define CRM_CORE_SESSION_H

/*
 * LifeCRM - Session Store with Per-Session CSRF Tokens
 *
 * NASA Power of Ten Compliance:
 * - Rule 2: All loops have fixed upper bounds
 * - Rule 3: NO malloc in request paths - pre-allocated array
 * - Rule 4: All functions < 60 lines
 * - Rule 5: High assertion density (2+ per function)
 * - Rule 7: All return values checked
 *
 * Thread-safe session management with CSRF token protection.
 */

#include "core/error.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Forward declaration for database handle */
struct Database;

/* NASA Rule 2: Fixed bounds */
#define SESSION_MAX_SLOTS 256
#define SESSION_ID_LEN 64      /* 32 bytes as hex */
#define SESSION_CSRF_LEN 64    /* 32 bytes as hex */

/* Session structure - pre-allocated (NASA Rule 3) */
typedef struct {
    bool active;
    char session_id[SESSION_ID_LEN + 1];
    char csrf_token[SESSION_CSRF_LEN + 1];
    int64_t user_id;        /* Authenticated user ID, 0 if not logged in */
    char username[64];      /* Cached username for display */
    uint64_t created_at;
    uint64_t last_activity;
} Session;

/* Opaque session store type */
typedef struct SessionStore SessionStore;

/*
 * Create and initialize session store.
 * Pre-allocates all memory (NASA Rule 3).
 *
 * @param db Database handle for persistence (may be NULL for in-memory only)
 * @param out Output pointer for created store
 * @return CRM_OK on success, error code otherwise
 */
CrmError session_store_create(struct Database *db, SessionStore **out);

/*
 * Load all sessions from database on startup.
 * Populates in-memory session store from persistent storage.
 *
 * @param store Session store
 * @return CRM_OK on success, error code otherwise
 */
CrmError session_store_load_all(SessionStore *store);

/*
 * Destroy session store and cleanup resources.
 * Safe to call with NULL.
 *
 * @param store Session store to destroy
 */
void session_store_destroy(SessionStore *store);

/*
 * Get existing session or create new one.
 * Thread-safe with minimal critical section.
 *
 * @param store Session store
 * @param session_id Session ID (NULL to create new session)
 * @param out Output pointer for session (borrowed pointer)
 * @return CRM_OK on success, CRM_ERR_OVERFLOW if store full
 */
CrmError session_get_or_create(SessionStore *store, const char *session_id,
                                Session **out);

/*
 * Get CSRF token for session ID.
 * Thread-safe lookup with constant-time comparison.
 *
 * @param store Session store
 * @param session_id Session ID to lookup
 * @param out_token Output pointer for CSRF token (borrowed pointer)
 * @return CRM_OK on success, CRM_ERR_NOT_FOUND if session doesn't exist
 */
CrmError session_get_csrf_token(SessionStore *store, const char *session_id,
                                 const char **out_token);

/*
 * Rotate CSRF token for session (used on login/logout).
 * Generates new cryptographically random token.
 *
 * @param store Session store
 * @param session_id Session ID
 * @return CRM_OK on success, CRM_ERR_NOT_FOUND if session doesn't exist
 */
CrmError session_rotate_csrf(SessionStore *store, const char *session_id);

/*
 * Destroy specific session (logout).
 * Thread-safe with constant-time lookup.
 *
 * @param store Session store
 * @param session_id Session ID to destroy
 * @return CRM_OK on success, CRM_ERR_NOT_FOUND if session doesn't exist
 */
CrmError session_destroy(SessionStore *store, const char *session_id);

/*
 * Cleanup expired sessions.
 * Thread-safe with bounded iteration (NASA Rule 2).
 *
 * @param store Session store
 * @param max_age_ms Maximum session age in milliseconds
 * @return Number of sessions removed
 */
int session_cleanup_expired(SessionStore *store, uint64_t max_age_ms);

/*
 * Set authenticated user for session.
 * Used after successful login to associate session with user.
 * NASA Rule 5: Asserts on all inputs.
 *
 * @param store Session store
 * @param session_id Session ID
 * @param user_id User ID to set
 * @param username Username to cache (max 63 chars, will be truncated if longer)
 * @return CRM_OK on success, CRM_ERR_NOT_FOUND if session doesn't exist
 */
CrmError session_set_user(SessionStore *store, const char *session_id,
                          int64_t user_id, const char *username);

/*
 * Clear authenticated user from session (logout).
 * Resets user_id to 0 and clears username.
 * NASA Rule 5: Asserts on all inputs.
 *
 * @param store Session store
 * @param session_id Session ID
 * @return CRM_OK on success, CRM_ERR_NOT_FOUND if session doesn't exist
 */
CrmError session_clear_user(SessionStore *store, const char *session_id);

/*
 * Get authenticated user ID from session.
 * Thread-safe lookup.
 * NASA Rule 5: Asserts on all inputs.
 *
 * @param store Session store
 * @param session_id Session ID
 * @param out_user_id Output user ID (0 if not authenticated)
 * @return CRM_OK on success, CRM_ERR_NOT_FOUND if session doesn't exist
 */
CrmError session_get_user_id(SessionStore *store, const char *session_id,
                              int64_t *out_user_id);

#endif /* CRM_CORE_SESSION_H */
