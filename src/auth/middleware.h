#ifndef CRM_AUTH_MIDDLEWARE_H
#define CRM_AUTH_MIDDLEWARE_H

/*
 * LifeCRM - Authentication Middleware
 *
 * NASA Power of Ten Compliance:
 * - Rule 3: No allocations in middleware (stack only)
 * - Rule 4: All functions < 60 lines
 * - Rule 5: Assert on inputs
 *
 * Provides authentication checks for protected routes.
 * Redirects to /login if not authenticated.
 */

#include "http/server.h"
#include "core/session.h"
#include <stdbool.h>

/*
 * Check if request is authenticated.
 * Returns true if session has valid user_id > 0.
 *
 * @param req HTTP request with session
 * @param store Session store to query
 * @return true if authenticated
 */
bool auth_is_authenticated(const HttpRequest *req, SessionStore *store);

/*
 * Get authenticated user ID from request.
 *
 * @param req HTTP request
 * @param store Session store
 * @param out_user_id Output user ID (0 if not authenticated)
 * @return CRM_OK on success
 */
CrmError auth_get_user_id(const HttpRequest *req, SessionStore *store, int64_t *out_user_id);

/*
 * Require authentication - redirect to login if not authenticated.
 * Call at start of protected handlers.
 *
 * @param req HTTP request
 * @param resp HTTP response (for redirect)
 * @param store Session store
 * @return true if authenticated, false if redirected to login
 */
bool auth_require(const HttpRequest *req, HttpResponse *resp, SessionStore *store);

#endif /* CRM_AUTH_MIDDLEWARE_H */
