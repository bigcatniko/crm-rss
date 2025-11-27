#ifndef CRM_HANDLERS_AUTH_H
#define CRM_HANDLERS_AUTH_H

/*
 * LifeCRM - Authentication Handlers
 *
 * User login, logout, and registration endpoints.
 * All endpoints return HTML (full page or HTMX fragments).
 * Security: CSRF validation, rate limiting, generic error messages.
 */

#include "http/server.h"
#include "http/ratelimit.h"
#include "db/sqlite.h"
#include "config.h"

#if CRM_THREADING_ENABLED
#include "db/pool.h"
#endif

/* Handler context */
typedef struct {
    Database *db;           /* Single-threaded mode: direct connection */
#if CRM_THREADING_ENABLED
    DbPool *db_pool;        /* Multi-threaded mode: connection pool */
#endif
    SessionStore *session_store;  /* Session store for authentication */
    RateLimiter *auth_limiter;    /* Stricter rate limiter for auth endpoints */
} AuthCtx;

/*
 * Initialize authentication rate limiter.
 * Must be called before registering routes.
 * Allocates a stricter rate limiter for auth endpoints.
 *
 * @param ctx Auth context to initialize limiter for
 * @return CRM_OK on success
 */
CrmError auth_init_rate_limiter(AuthCtx *ctx);

/*
 * GET /login - Login form page
 * Shows login form with username/password fields and CSRF token.
 * If already logged in, redirects to dashboard.
 */
CrmError handler_login_page(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /login - Process login
 * Parses form: username, password, _csrf
 * Validates CSRF token, queries user, verifies password.
 * On success: binds user to session, redirects to dashboard.
 * On failure: shows generic error message.
 */
CrmError handler_login_submit(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /logout - Process logout
 * Validates CSRF token, clears user from session.
 * Redirects to login page.
 */
CrmError handler_logout(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /register - Registration form (optional admin feature)
 * Shows registration form for creating new users.
 */
CrmError handler_register_page(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /register - Process registration
 * Creates new user account with hashed password.
 */
CrmError handler_register_submit(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * Register authentication routes with server.
 */
CrmError auth_register_routes(HttpServer *server, AuthCtx *ctx);

#endif /* CRM_HANDLERS_AUTH_H */
