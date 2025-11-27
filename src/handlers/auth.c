/*
 * LifeCRM - Authentication Handlers
 *
 * Login, logout, and user registration.
 * NASA Rule 5: Assertions on all handler preconditions.
 * Security: Generic error messages, CSRF validation, password hashing, rate limiting.
 * Thread Safety: Uses db_pool_acquire/release in multi-threaded mode.
 */

#include "handlers/auth.h"
#include "render/html.h"
#include "http/parser.h"
#include "http/response.h"
#include "http/ratelimit.h"
#include "util/log.h"
#include "util/string.h"
#include "auth/password.h"

#include <string.h>
#include <stdlib.h>
#include <sqlite3.h>

/*
 * Initialize authentication rate limiter with stricter limits.
 * NASA Rule 3: All allocation at startup.
 * Security: Limits brute force login attempts.
 */
CrmError auth_init_rate_limiter(AuthCtx *ctx)
{
    CRM_CHECK_NULL(ctx);

    /* Create stricter rate limiter for auth endpoints */
    CrmError err = ratelimit_create(&ctx->auth_limiter,
                                    1,  /* 1 request per second refill */
                                    CRM_AUTH_RATELIMIT_REQUESTS,  /* 5 max attempts */
                                    CRM_RATELIMIT_MAX_CLIENTS);
    if (err != CRM_OK) {
        log_error("Failed to create auth rate limiter: %s", crm_error_str(err));
        return err;
    }

    log_info("Auth rate limiter initialized: %d requests per %d second window",
             CRM_AUTH_RATELIMIT_REQUESTS, CRM_AUTH_RATELIMIT_WINDOW_S);
    return CRM_OK;
}

/*
 * Helper: Check auth rate limit and return 429 if exceeded.
 * Returns CRM_OK if allowed, otherwise sets 429 response.
 * Uses session_id as rate limit key (per-session protection).
 */
static CrmError check_auth_rate_limit(AuthCtx *ctx, const HttpRequest *req, HttpResponse *resp)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);

    /* Skip if rate limiter not initialized */
    if (ctx->auth_limiter == NULL) {
        return CRM_OK;
    }

    /* Use session_id as rate limit key - each session gets its own limit */
    const char *rate_key = req->session_id[0] ? req->session_id : "anonymous";

    /* Check rate limit */
    if (!ratelimit_allow(ctx->auth_limiter, rate_key)) {
        log_warn("Auth rate limit exceeded for session=%s", rate_key);

        /* Add rate limit headers */
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", ratelimit_get_limit(ctx->auth_limiter));
        CRM_CHECK(http_response_add_header(resp, "X-RateLimit-Limit", buf));

        snprintf(buf, sizeof(buf), "%d", ratelimit_remaining(ctx->auth_limiter, rate_key));
        CRM_CHECK(http_response_add_header(resp, "X-RateLimit-Remaining", buf));

        snprintf(buf, sizeof(buf), "%d", ratelimit_reset_seconds(ctx->auth_limiter, rate_key));
        CRM_CHECK(http_response_add_header(resp, "Retry-After", buf));

        return http_response_error(resp, HTTP_429_TOO_MANY_REQUESTS,
                                   "Too many login attempts. Please try again later.", req);
    }

    return CRM_OK;
}

/*
 * Database connection helper macros for thread-safe access.
 * In single-threaded mode, use direct db pointer.
 * In multi-threaded mode, acquire from pool and release after use.
 */
#if CRM_THREADING_ENABLED
#define DB_ACQUIRE(ctx, db_ptr) \
    Database *db_ptr = NULL; \
    CrmError _db_err = (ctx)->db_pool ? db_pool_acquire((ctx)->db_pool, &db_ptr) : CRM_OK; \
    if (_db_err != CRM_OK) return _db_err; \
    if (db_ptr == NULL) db_ptr = (ctx)->db

#define DB_RELEASE(ctx, db_ptr) \
    do { if ((ctx)->db_pool && db_ptr != (ctx)->db) db_pool_release((ctx)->db_pool, db_ptr); } while(0)
#else
#define DB_ACQUIRE(ctx, db_ptr) Database *db_ptr = (ctx)->db
#define DB_RELEASE(ctx, db_ptr) ((void)0)
#endif

/* Helper: Render login form */
static CrmError render_login_form(HtmlBuilder *hb, const char *error_msg)
{
    CRM_CHECK_NULL(hb);

    CRM_CHECK(html_card_start(hb, NULL));
    CRM_CHECK(html_write_raw(hb, "<h2 class=\"text-center mb-2\">Login to LifeCRM</h2>\n"));

    /* Show error message if present */
    if (error_msg && *error_msg) {
        CRM_CHECK(html_writef(hb,
            "<div class=\"alert alert-error\" role=\"alert\">%s</div>\n",
            error_msg));
    }

    /* Login form with HTMX support */
    CRM_CHECK(html_form_start(hb, "/login", "POST", "#login-card", NULL));

    CRM_CHECK(html_input(hb, "text", "username", "Username", NULL));
    CRM_CHECK(html_input(hb, "password", "password", "Password", NULL));

    CRM_CHECK(html_write_raw(hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(hb, "submit", "Login", "btn-primary"));
    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    CRM_CHECK(html_form_end(hb));

    /* Link to registration */
    CRM_CHECK(html_write_raw(hb, "<p class=\"text-center mt-2\">Don't have an account? "
        "<a href=\"/register\" hx-get=\"/register\" hx-target=\"#main-content\" hx-push-url=\"true\">Register</a></p>\n"));

    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/* GET /login - Login form page */
CrmError handler_login_page(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    AuthCtx *ctx = (AuthCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));

    /* Check if already logged in */
    int64_t user_id = 0;
    if (session_get_user_id(ctx->session_store, req->session_id, &user_id) == CRM_OK && user_id > 0) {
        /* Already logged in - redirect to dashboard */
        if (req->is_htmx) {
            CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/"));
            CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
            return CRM_OK;
        }
        return http_response_redirect(resp, "/");
    }

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(&hb, "Login", NULL));
    }

    CRM_CHECK(html_write_raw(&hb, "<div id=\"login-card\" class=\"container-sm mt-4\">\n"));
    CRM_CHECK(render_login_form(&hb, NULL));
    CRM_CHECK(html_write_raw(&hb, "</div>\n"));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_end(&hb));
    }

    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

/* Helper: Parse login form fields */
typedef struct {
    const char *username;
    const char *password;
    const char *csrf;
} LoginFormData;

static CrmError parse_login_form(const HttpRequest *req, HttpResponse *resp,
                                 LoginFormData *form_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(form_data);

    /* Initialize form data */
    form_data->username = NULL;
    form_data->password = NULL;
    form_data->csrf = NULL;

    /* Parse form data - NASA Rule 2: bounded array */
    FormParam params[8];
    size_t param_count = 0;

    if (req->body && req->body_len > 0) {
        CrmError err = http_parse_form(req->body, req->body_len, resp->arena,
                                       params, 8, &param_count);
        if (err != CRM_OK) {
            return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid form data", req);
        }
    }

    /* Extract fields - NASA Rule 2: bounded loop */
    for (size_t i = 0; i < param_count && i < 8; i++) {
        if (str_eq(params[i].key, "username")) form_data->username = params[i].value;
        else if (str_eq(params[i].key, "password")) form_data->password = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) form_data->csrf = params[i].value;
    }

    return CRM_OK;
}

/* Helper: Query user by username */
typedef struct {
    int found;
    int64_t user_id;
    char password_hash[256];  /* Stored as "salt:hash" combined */
    char salt[64];            /* Extracted salt for verification */
    char hash[128];           /* Extracted hash for verification */
} UserLookupCtx;

static CrmError user_lookup_callback(void *user_data, int col_count,
                                     const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    UserLookupCtx *ctx = (UserLookupCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 2);

    ctx->found = 1;
    ctx->user_id = col_values[0] ? atoll(col_values[0]) : 0;

    /* Copy password hash - NASA Rule 2: bounded copy */
    if (col_values[1]) {
        size_t len = strlen(col_values[1]);
        if (len >= sizeof(ctx->password_hash)) {
            len = sizeof(ctx->password_hash) - 1;
        }
        memcpy(ctx->password_hash, col_values[1], len);
        ctx->password_hash[len] = '\0';

        /* Extract salt and hash from "salt:hash" format */
        char *colon = strchr(ctx->password_hash, ':');
        if (colon != NULL) {
            size_t salt_len = (size_t)(colon - ctx->password_hash);
            if (salt_len < sizeof(ctx->salt)) {
                memcpy(ctx->salt, ctx->password_hash, salt_len);
                ctx->salt[salt_len] = '\0';
            }
            size_t hash_len = strlen(colon + 1);
            if (hash_len < sizeof(ctx->hash)) {
                memcpy(ctx->hash, colon + 1, hash_len);
                ctx->hash[hash_len] = '\0';
            }
        }
    } else {
        ctx->password_hash[0] = '\0';
        ctx->salt[0] = '\0';
        ctx->hash[0] = '\0';
    }

    return CRM_OK;
}

/* Helper: Render login error response */
static CrmError render_login_error(const HttpRequest *req, HttpResponse *resp,
                                   AuthCtx *ctx, const char *error_msg)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(ctx);
    CRM_CHECK_NULL(error_msg);

    if (req->is_htmx) {
        /* HTMX: return card fragment with error */
        HtmlBuilder hb;
        CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));
        CRM_CHECK(render_login_form(&hb, error_msg));
        CRM_CHECK(http_response_set_status(resp, HTTP_401_UNAUTHORIZED));
        CRM_CHECK(html_send(resp, &hb));
        return CRM_OK;
    }

    /* Non-HTMX: render full page with error */
    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));
    CRM_CHECK(html_layout_start(&hb, "Login", NULL));
    CRM_CHECK(html_write_raw(&hb, "<div id=\"login-card\" class=\"container-sm mt-4\">\n"));
    CRM_CHECK(render_login_form(&hb, error_msg));
    CRM_CHECK(html_write_raw(&hb, "</div>\n"));
    CRM_CHECK(html_layout_end(&hb));
    CRM_CHECK(http_response_set_status(resp, HTTP_401_UNAUTHORIZED));
    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

/* Helper: Validate login credentials against database */
static CrmError validate_login_credentials(AuthCtx *ctx, const char *username,
                                           const char *password, int64_t *user_id)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(username != NULL);
    CRM_ASSERT(password != NULL);
    CRM_ASSERT(user_id != NULL);

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Query user by username - use sqlite3_mprintf %Q for SQL injection protection */
    char *sql = sqlite3_mprintf(
        "SELECT id, password_hash FROM users WHERE username = %Q LIMIT 1",
        username);
    if (sql == NULL) {
        DB_RELEASE(ctx, db);
        return CRM_ERR_ALLOC_FAILED;
    }

    UserLookupCtx lookup_ctx = { .found = 0, .user_id = 0 };
    CrmError err = db_query(db, sql, user_lookup_callback, &lookup_ctx);
    sqlite3_free(sql);  /* Free sqlite3_mprintf allocated memory */

    if (err != CRM_OK || !lookup_ctx.found) {
        DB_RELEASE(ctx, db);
        /* Security: Generic error - don't reveal if user exists */
        log_info("Login failed: user not found for username=%s", username);
        return CRM_ERR_NOT_FOUND;
    }

    DB_RELEASE(ctx, db);

    /* Verify password using SHA-256 + salt */
    bool valid = false;
    err = password_verify(password, lookup_ctx.salt, lookup_ctx.hash, &valid);
    if (err != CRM_OK || !valid) {
        /* Security: Generic error message */
        log_info("Login failed: invalid password for username=%s", username);
        return CRM_ERR_AUTH_FAILED;
    }

    *user_id = lookup_ctx.user_id;
    return CRM_OK;
}

/* Helper: Complete login by binding session and redirecting */
static CrmError complete_login(const HttpRequest *req, HttpResponse *resp,
                               AuthCtx *ctx, int64_t user_id, const char *username)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(username != NULL);

    /* Success: bind user to session */
    CrmError err = session_set_user(ctx->session_store, req->session_id, user_id, username);
    if (err != CRM_OK) {
        log_error("Failed to bind user to session: %s", crm_error_str(err));
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Login failed", req);
    }

    /* Rotate CSRF token on login for security */
    session_rotate_csrf(ctx->session_store, req->session_id);

    log_info("Login successful for user_id=%ld username=%s", (long)user_id, username);

    /* Redirect to dashboard */
    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/"));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }

    return http_response_redirect(resp, "/");
}

/* POST /login - Process login */
CrmError handler_login_submit(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    AuthCtx *ctx = (AuthCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Security: Check auth rate limit first */
    CrmError rate_err = check_auth_rate_limit(ctx, req, resp);
    if (rate_err != CRM_OK) {
        return rate_err;  /* Already set 429 response */
    }

    /* Parse form data */
    LoginFormData form_data;
    CRM_CHECK(parse_login_form(req, resp, &form_data));

    /* Security: Validate CSRF token */
    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, form_data.csrf)) {
        log_warn("CSRF validation failed for login");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    /* Validate required fields */
    if (!form_data.username || !*form_data.username || !form_data.password || !*form_data.password) {
        return render_login_error(req, resp, ctx, "Invalid credentials");
    }

    /* Validate credentials and get user ID */
    int64_t user_id = 0;
    CrmError err = validate_login_credentials(ctx, form_data.username, form_data.password, &user_id);
    if (err != CRM_OK) {
        return render_login_error(req, resp, ctx, "Invalid credentials");
    }

    /* Complete login process */
    return complete_login(req, resp, ctx, user_id, form_data.username);
}

/* POST /logout - Process logout */
CrmError handler_logout(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    AuthCtx *ctx = (AuthCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Parse body for CSRF token */
    FormParam params[4];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena,
                                  params, 4, &param_count));
    }

    const char *csrf = NULL;
    for (size_t i = 0; i < param_count && i < 4; i++) {
        if (str_eq(params[i].key, "_csrf")) {
            csrf = params[i].value;
            break;
        }
    }

    /* Security: Validate CSRF token */
    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for logout");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    /* Clear user from session */
    CrmError err = session_clear_user(ctx->session_store, req->session_id);
    if (err != CRM_OK && err != CRM_ERR_NOT_FOUND) {
        log_error("Failed to clear user from session: %s", crm_error_str(err));
    }

    /* Rotate CSRF token on logout for security */
    session_rotate_csrf(ctx->session_store, req->session_id);

    log_info("Logout successful for session=%s", req->session_id);

    /* Redirect to login page */
    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/login"));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }
    return http_response_redirect(resp, "/login");
}

/* Helper: Render registration form */
static CrmError render_register_form(HtmlBuilder *hb, const char *error_msg)
{
    CRM_CHECK_NULL(hb);

    CRM_CHECK(html_card_start(hb, NULL));
    CRM_CHECK(html_write_raw(hb, "<h2 class=\"text-center mb-2\">Register</h2>\n"));

    /* Show error message if present */
    if (error_msg && *error_msg) {
        CRM_CHECK(html_writef(hb,
            "<div class=\"alert alert-error\" role=\"alert\">%s</div>\n",
            error_msg));
    }

    /* Registration form */
    CRM_CHECK(html_form_start(hb, "/register", "POST", "#register-card", NULL));

    CRM_CHECK(html_input(hb, "text", "username", "Username", NULL));
    CRM_CHECK(html_input(hb, "password", "password", "Password", NULL));
    CRM_CHECK(html_input(hb, "password", "password_confirm", "Confirm Password", NULL));
    CRM_CHECK(html_input(hb, "text", "full_name", "Full Name (optional)", NULL));

    CRM_CHECK(html_write_raw(hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(hb, "submit", "Register", "btn-primary"));
    CRM_CHECK(html_writef(hb,
        "  <a href=\"/login\" class=\"btn btn-secondary\">Back to Login</a>\n"));
    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    CRM_CHECK(html_form_end(hb));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/* GET /register - Registration form */
CrmError handler_register_page(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    AuthCtx *ctx = (AuthCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(&hb, "Register", NULL));
    }

    CRM_CHECK(html_write_raw(&hb, "<div id=\"register-card\" class=\"container-sm mt-4\">\n"));
    CRM_CHECK(render_register_form(&hb, NULL));
    CRM_CHECK(html_write_raw(&hb, "</div>\n"));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_end(&hb));
    }

    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

/* Helper: Parse registration form */
typedef struct {
    const char *username;
    const char *password;
    const char *password_confirm;
    const char *full_name;
    const char *csrf;
} RegisterFormData;

static CrmError parse_register_form(const HttpRequest *req, HttpResponse *resp,
                                    RegisterFormData *form_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(form_data);

    /* Initialize form data */
    form_data->username = NULL;
    form_data->password = NULL;
    form_data->password_confirm = NULL;
    form_data->full_name = NULL;
    form_data->csrf = NULL;

    /* Parse form data */
    FormParam params[16];
    size_t param_count = 0;

    if (req->body && req->body_len > 0) {
        CrmError err = http_parse_form(req->body, req->body_len, resp->arena,
                                       params, 16, &param_count);
        if (err != CRM_OK) {
            return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid form data", req);
        }
    }

    /* Extract fields */
    for (size_t i = 0; i < param_count && i < 16; i++) {
        if (str_eq(params[i].key, "username")) form_data->username = params[i].value;
        else if (str_eq(params[i].key, "password")) form_data->password = params[i].value;
        else if (str_eq(params[i].key, "password_confirm")) form_data->password_confirm = params[i].value;
        else if (str_eq(params[i].key, "full_name")) form_data->full_name = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) form_data->csrf = params[i].value;
    }

    return CRM_OK;
}

/* Helper: Render registration error */
static CrmError render_register_error(const HttpRequest *req, HttpResponse *resp,
                                      AuthCtx *ctx, const char *error_msg)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(ctx);
    CRM_CHECK_NULL(error_msg);

    if (req->is_htmx) {
        HtmlBuilder hb;
        CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));
        CRM_CHECK(render_register_form(&hb, error_msg));
        CRM_CHECK(http_response_set_status(resp, HTTP_400_BAD_REQUEST));
        CRM_CHECK(html_send(resp, &hb));
        return CRM_OK;
    }

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));
    CRM_CHECK(html_layout_start(&hb, "Register", NULL));
    CRM_CHECK(html_write_raw(&hb, "<div id=\"register-card\" class=\"container-sm mt-4\">\n"));
    CRM_CHECK(render_register_form(&hb, error_msg));
    CRM_CHECK(html_write_raw(&hb, "</div>\n"));
    CRM_CHECK(html_layout_end(&hb));
    CRM_CHECK(http_response_set_status(resp, HTTP_400_BAD_REQUEST));
    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

/* Helper: Validate registration form data */
static CrmError validate_registration_form(const RegisterFormData *form_data,
                                           const HttpRequest *req, HttpResponse *resp, AuthCtx *ctx)
{
    CRM_ASSERT(form_data != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(ctx != NULL);

    /* Validate required fields */
    if (!form_data->username || !*form_data->username) {
        return render_register_error(req, resp, ctx, "Username is required");
    }

    if (!form_data->password || !*form_data->password) {
        return render_register_error(req, resp, ctx, "Password is required");
    }

    /* Validate password confirmation */
    if (!form_data->password_confirm || strcmp(form_data->password, form_data->password_confirm) != 0) {
        return render_register_error(req, resp, ctx, "Passwords do not match");
    }

    /* Validate username length - NASA Rule 2: bounded check */
    size_t username_len = strlen(form_data->username);
    if (username_len < 3 || username_len > 50) {
        return render_register_error(req, resp, ctx, "Username must be 3-50 characters");
    }

    /* Validate password strength */
    if (strlen(form_data->password) < 8) {
        return render_register_error(req, resp, ctx, "Password must be at least 8 characters");
    }

    return CRM_OK;
}

/* Helper: Create user account with hashed password */
static CrmError create_user_account(AuthCtx *ctx, const RegisterFormData *form_data,
                                    const HttpRequest *req, HttpResponse *resp, int64_t *user_id)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(form_data != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(user_id != NULL);

    /* Hash password using SHA-256 + salt */
    char salt[64];
    char hash[128];
    CrmError hash_err = password_hash(form_data->password, salt, sizeof(salt), hash, sizeof(hash));
    if (hash_err != CRM_OK) {
        log_error("Failed to hash password: %s", crm_error_str(hash_err));
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Registration failed", req);
    }

    /* Combine salt:hash for storage */
    char password_hash[256];
    snprintf(password_hash, sizeof(password_hash), "%s:%s", salt, hash);

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Insert user - NASA Rule 2: bounded SQL buffer */
    CrmError err = db_user_insert(db, form_data->username, password_hash, form_data->full_name, user_id);

    DB_RELEASE(ctx, db);

    if (err == CRM_ERR_ALREADY_EXISTS) {
        return render_register_error(req, resp, ctx, "Username already exists");
    } else if (err != CRM_OK) {
        log_error("Failed to create user: %s", crm_error_str(err));
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Registration failed", req);
    }

    log_info("User registered: user_id=%ld username=%s", (long)*user_id, form_data->username);
    return CRM_OK;
}

/* POST /register - Process registration */
CrmError handler_register_submit(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    AuthCtx *ctx = (AuthCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Security: Check auth rate limit first */
    CrmError rate_err = check_auth_rate_limit(ctx, req, resp);
    if (rate_err != CRM_OK) {
        return rate_err;  /* Already set 429 response */
    }

    /* Parse form data */
    RegisterFormData form_data;
    CRM_CHECK(parse_register_form(req, resp, &form_data));

    /* Security: Validate CSRF token */
    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, form_data.csrf)) {
        log_warn("CSRF validation failed for registration");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    /* Validate form fields */
    CRM_CHECK(validate_registration_form(&form_data, req, resp, ctx));

    /* Create user account */
    int64_t user_id;
    CRM_CHECK(create_user_account(ctx, &form_data, req, resp, &user_id));

    /* Redirect to login page */
    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/login"));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }

    return http_response_redirect(resp, "/login");
}

/* Register authentication routes */
CrmError auth_register_routes(HttpServer *server, AuthCtx *ctx)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(ctx);

    HttpRoute routes[] = {
        { HTTP_GET, "/login", handler_login_page, ctx },
        { HTTP_POST, "/login", handler_login_submit, ctx },
        { HTTP_POST, "/logout", handler_logout, ctx },
        { HTTP_GET, "/register", handler_register_page, ctx },
        { HTTP_POST, "/register", handler_register_submit, ctx },
    };

    /* NASA Rule 2: bounded loop */
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        CRM_CHECK(http_server_add_route(server, &routes[i]));
    }

    return CRM_OK;
}
