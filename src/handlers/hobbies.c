/*
 * LifeCRM - Hobbies Handler
 *
 * Hobby tracking and activity logging.
 * Thread Safety: Uses db_pool_acquire/release in multi-threaded mode.
 */

#include "handlers/hobbies.h"
#include "auth/middleware.h"
#include "render/html.h"
#include "http/parser.h"
#include "util/log.h"
#include "util/string.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sqlite3.h>

/*
 * Database connection helper macros for thread-safe access.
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

static CrmError render_hobby_buttons(HtmlBuilder *hb, int64_t id)
{
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(id > 0);

    char view_url[64];
    char edit_url[64];
    char delete_url[64];
    int written;

    written = snprintf(view_url, sizeof(view_url), "/hobbies/%ld", (long)id);
    if (written < 0 || (size_t)written >= sizeof(view_url)) {
        return CRM_ERR_OVERFLOW;
    }

    written = snprintf(edit_url, sizeof(edit_url), "/hobbies/%ld/edit", (long)id);
    if (written < 0 || (size_t)written >= sizeof(edit_url)) {
        return CRM_ERR_OVERFLOW;
    }

    written = snprintf(delete_url, sizeof(delete_url), "/hobbies/%ld", (long)id);
    if (written < 0 || (size_t)written >= sizeof(delete_url)) {
        return CRM_ERR_OVERFLOW;
    }

    CRM_CHECK(html_writef(hb,
        "    <a href=\"%r\" class=\"btn btn-sm btn-primary\" "
        "hx-get=\"%r\" hx-target=\"#main-content\">View</a>\n",
        view_url, view_url));

    CRM_CHECK(html_writef(hb,
        "    <a href=\"%r\" class=\"btn btn-sm btn-secondary\" "
        "hx-get=\"%r\" hx-target=\"#main-content\">Edit</a>\n",
        edit_url, edit_url));

    const char *csrf_json = html_get_csrf_json(hb);
    CRM_CHECK(html_writef(hb,
        "    <button class=\"btn btn-sm btn-danger\" "
        "hx-delete=\"%r\" hx-vals='%r' "
        "hx-target=\"#hobby-%ld\" hx-swap=\"outerHTML\" "
        "hx-confirm=\"Delete this hobby?\">Delete</button>\n",
        delete_url, csrf_json, (long)id));

    return CRM_OK;
}

static CrmError render_hobby_item(HtmlBuilder *hb, int64_t id,
                                   const char *name, const char *category)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(name);
    CRM_ASSERT(id > 0);

    CRM_CHECK(html_writef(hb,
        "<div class=\"list-item\" id=\"hobby-%ld\">\n"
        "  <div>\n"
        "    <strong>%s</strong>\n",
        (long)id, name));

    if (category && *category) {
        CRM_CHECK(html_writef(hb, "    <div class=\"text-sm text-muted\">%s</div>\n", category));
    }

    CRM_CHECK(html_write_raw(hb, "  </div>\n  <div class=\"flex gap-sm\">\n"));
    CRM_CHECK(render_hobby_buttons(hb, id));
    CRM_CHECK(html_write_raw(hb, "  </div>\n</div>\n"));

    return CRM_OK;
}

/* Query callback for listing hobbies */
typedef struct {
    HtmlBuilder *hb;
    int count;
} HobbyListCtx;

static CrmError hobby_list_callback(void *user_data, int col_count,
                                    const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    HobbyListCtx *ctx = (HobbyListCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 3);

    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *name = col_values[1] ? col_values[1] : "";
    const char *category = col_values[2];

    CRM_CHECK(render_hobby_item(ctx->hb, id, name, category));
    ctx->count++;

    return CRM_OK;
}

/* Query callback for weekly activity summary */
typedef struct {
    HtmlBuilder *hb;
    int count;
} WeeklyActivityCtx;

static CrmError weekly_activity_callback(void *user_data, int col_count,
                                         const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    WeeklyActivityCtx *ctx = (WeeklyActivityCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 2);

    const char *name = col_values[0] ? col_values[0] : "Unknown";
    int64_t total_minutes = col_values[1] ? atoll(col_values[1]) : 0;

    if (total_minutes > 0) {
        int hours = (int)(total_minutes / 60);
        int minutes = (int)(total_minutes % 60);

        CRM_CHECK(html_write_raw(ctx->hb, "<div class=\"flex justify-between items-center py-1\">\n"));
        CRM_CHECK(html_writef(ctx->hb, "  <span>%s</span>\n", name));

        if (hours > 0) {
            CRM_CHECK(html_writef(ctx->hb, "  <span class=\"text-muted\">%dh %dm</span>\n", hours, minutes));
        } else {
            CRM_CHECK(html_writef(ctx->hb, "  <span class=\"text-muted\">%dm</span>\n", minutes));
        }

        CRM_CHECK(html_write_raw(ctx->hb, "</div>\n"));
        ctx->count++;
    }

    return CRM_OK;
}

/*
 * Helper: Render hobby list section with all hobbies.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_hobby_list_section(HtmlBuilder *hb, Database *db)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);

    /* Your Hobbies card */
    CRM_CHECK(html_card_start(hb, "Your Hobbies"));
    CRM_CHECK(html_write_raw(hb, "<div id=\"hobby-list\">\n"));

    /* Query hobbies - bounded by LIMIT 100 (NASA Rule 1) */
    HobbyListCtx hobby_list = { .hb = hb, .count = 0 };
    const char *hobbies_sql = "SELECT id, name, category FROM hobbies ORDER BY name LIMIT 100";
    CrmError err = db_query(db, hobbies_sql, hobby_list_callback, &hobby_list);

    if (err != CRM_OK) {
        return err;
    }

    if (hobby_list.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No hobbies tracked yet",
                                   "/hobbies/new", "Add your first hobby"));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/*
 * Helper: Render weekly activity section with hobby time logs.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_weekly_activity_section(HtmlBuilder *hb, Database *db)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);

    /* This Week's Activity card */
    CRM_CHECK(html_card_start(hb, "This Week's Activity"));
    CRM_CHECK(html_write_raw(hb, "<div id=\"weekly-activity\">\n"));

    /* Query weekly activity */
    WeeklyActivityCtx activity_ctx = { .hb = hb, .count = 0 };
    const char *activity_sql =
        "SELECT h.name, SUM(hl.duration_minutes) as total_minutes "
        "FROM hobbies h "
        "LEFT JOIN hobby_logs hl ON h.id = hl.hobby_id "
        "  AND hl.logged_at >= strftime('%s', 'now', 'weekday 0', '-7 days') "
        "GROUP BY h.id "
        "HAVING total_minutes > 0 "
        "ORDER BY total_minutes DESC";

    CrmError err = db_query(db, activity_sql, weekly_activity_callback, &activity_ctx);

    if (err != CRM_OK) {
        return err;
    }

    if (activity_ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No activity logged this week", NULL, NULL));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/*
 * Helper: Render page header with title and add button.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_hobbies_header(HtmlBuilder *hb)
{
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(hb->arena != NULL);  /* NASA Rule 5: Second assertion */

    CRM_CHECK(html_write_raw(hb,
        "<div class=\"flex justify-between items-center mb-2\">\n"
        "  <h1>Hobbies</h1>\n"
        "  <button class=\"btn btn-primary\" hx-get=\"/hobbies/new\" hx-target=\"#hobbies-content\">"
        "Add Hobby</button>\n"
        "</div>\n"));

    CRM_CHECK(html_write_raw(hb, "<div id=\"hobbies-content\">\n"));

    return CRM_OK;
}

/*
 * GET /hobbies - List all hobbies with weekly activity summary.
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_list(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;  /* Already redirected to login */
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Initialize HTML builder */
    HtmlBuilder hb;
    CrmError init_err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (init_err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return init_err;
    }

    /* Start layout if not HTMX request */
    if (!req->is_htmx) {
        CrmError err = html_layout_start(&hb, "Hobbies", "/hobbies");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    /* Render all sections using helper functions */
    CrmError err;
    if ((err = render_hobbies_header(&hb)) != CRM_OK ||
        (err = render_hobby_list_section(&hb, db)) != CRM_OK ||
        (err = render_weekly_activity_section(&hb, db)) != CRM_OK) {
        DB_RELEASE(ctx, db);
        return err;
    }

    CRM_CHECK(html_write_raw(&hb, "</div>\n"));
    CRM_CHECK(html_write_raw(&hb, "<div id=\"hobbies-modal\"></div>\n"));

    /* End layout if not HTMX request */
    if (!req->is_htmx) {
        if ((err = html_layout_end(&hb)) != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    /* Release DB connection before sending response */
    DB_RELEASE(ctx, db);

    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

/*
 * Helper: Parse and validate hobby form data from request.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError parse_hobby_form(const HttpRequest *req, HttpResponse *resp,
                                  const char **out_name, const char **out_category,
                                  const char **out_description, int64_t *out_goal,
                                  const char **out_csrf)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(out_name);
    CRM_CHECK_NULL(out_category);
    CRM_CHECK_NULL(out_description);
    CRM_CHECK_NULL(out_goal);
    CRM_CHECK_NULL(out_csrf);

    /* Parse form data */
    FormParam params[16];
    size_t param_count = 0;

    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena,
                                  params, 16, &param_count));
    }

    const char *name = NULL;
    const char *category = NULL;
    const char *description = NULL;
    const char *goal_str = NULL;
    const char *csrf = NULL;

    /* Extract form fields */
    for (size_t i = 0; i < param_count; i++) {
        if (str_eq(params[i].key, "name")) name = params[i].value;
        else if (str_eq(params[i].key, "category")) category = params[i].value;
        else if (str_eq(params[i].key, "description")) description = params[i].value;
        else if (str_eq(params[i].key, "goal_minutes_weekly")) goal_str = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) csrf = params[i].value;
    }

    /* Parse goal minutes */
    int64_t goal_minutes = 0;
    if (goal_str && *goal_str) {
        if (str_parse_int64(goal_str, &goal_minutes) != CRM_OK) {
            goal_minutes = 0;  /* Reset on parse error */
        }
        /* NASA Rule 7: Validate goal_minutes bounds (max 10080 minutes = 7 days) */
        if (goal_minutes < 0 || goal_minutes > 10080) {
            goal_minutes = 0;  /* Reset if out of bounds */
        }
    }

    /* Set output values */
    *out_name = name;
    *out_category = category;
    *out_description = description;
    *out_goal = goal_minutes;
    *out_csrf = csrf;

    return CRM_OK;
}

/*
 * Helper: Update hobby with optional description and goal.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError update_hobby_optional_fields(Database *db, int64_t id,
                                              const char *description, int64_t goal_minutes)
{
    CRM_CHECK_NULL(db);
    CRM_ASSERT(id > 0);

    /* Only update if description or goal provided */
    if (!description && goal_minutes <= 0) {
        return CRM_OK;
    }

    /* Use sqlite3_mprintf for safe SQL construction */
    char *sql = sqlite3_mprintf(
        "UPDATE hobbies SET description=%Q, goal_minutes_weekly=%lld WHERE id=%lld",
        description ? description : "",
        (sqlite3_int64)goal_minutes,
        (sqlite3_int64)id);

    if (sql == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_exec(db, sql);
    sqlite3_free(sql);

    return err;
}

/*
 * POST /hobbies - Create a new hobby.
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_create(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* Parse and validate form */
    const char *name, *category, *description, *csrf;
    int64_t goal_minutes;
    CRM_CHECK(parse_hobby_form(req, resp, &name, &category, &description, &goal_minutes, &csrf));

    /* Security: Validate CSRF token */
    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for hobby create");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    if (!name || !*name) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Name required", req);
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Insert hobby and get ID */
    int64_t id;
    CrmError err = db_hobby_insert(db, name, category, &id);

    /* Update with optional fields if insert succeeded */
    if (err == CRM_OK) {
        err = update_hobby_optional_fields(db, id, description, goal_minutes);
    }

    DB_RELEASE(ctx, db);

    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to create hobby", req);
    }

    log_info("Created hobby: %s (id=%ld)", name, (long)id);

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/hobbies"));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }
    return http_response_redirect(resp, "/hobbies");
}

/* Helper function to extract hobby ID from path */
static CrmError extract_hobby_id(const char *path, int64_t *out_id)
{
    CRM_CHECK_NULL(path);
    CRM_CHECK_NULL(out_id);
    CRM_ASSERT(path[0] == '/');  /* NASA Rule 5: Second assertion - path must start with / */

    if (strncmp(path, "/hobbies/", 9) != 0) {
        return CRM_ERR_INVALID_ARG;
    }

    /* Find end of ID (before / or end of string) */
    const char *id_start = path + 9;
    const char *id_end = id_start;
    while (*id_end && *id_end != '/') {
        id_end++;
    }

    /* Create temporary null-terminated string for parsing */
    size_t id_len = (size_t)(id_end - id_start);
    if (id_len == 0 || id_len > 20) {
        return CRM_ERR_INVALID_ARG;
    }

    char id_buf[21];
    memcpy(id_buf, id_start, id_len);
    id_buf[id_len] = '\0';

    if (str_parse_int64(id_buf, out_id) != CRM_OK || *out_id <= 0) {
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/* Helper function to extract hobby log ID from path */
static CrmError extract_hobby_log_id(const char *path, int64_t *out_id)
{
    CRM_CHECK_NULL(path);
    CRM_CHECK_NULL(out_id);
    CRM_ASSERT(path[0] == '/');  /* NASA Rule 5: Second assertion - path must start with / */

    if (strncmp(path, "/hobbies/logs/", 14) != 0) {
        return CRM_ERR_INVALID_ARG;
    }

    /* Find end of ID (before / or end of string) */
    const char *id_start = path + 14;
    const char *id_end = id_start;
    while (*id_end && *id_end != '/') {
        id_end++;
    }

    /* Create temporary null-terminated string for parsing */
    size_t id_len = (size_t)(id_end - id_start);
    if (id_len == 0 || id_len > 20) {
        return CRM_ERR_INVALID_ARG;
    }

    char id_buf[21];
    memcpy(id_buf, id_start, id_len);
    id_buf[id_len] = '\0';

    if (str_parse_int64(id_buf, out_id) != CRM_OK || *out_id <= 0) {
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/* Query callback for hobby details */
typedef struct {
    int64_t id;
    char name[256];
    char category[64];
    char description[512];
    int64_t goal_minutes;
    int found;
} HobbyDetails;

static CrmError hobby_details_callback(void *user_data, int col_count,
                                        const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    HobbyDetails *details = (HobbyDetails *)user_data;
    CRM_ASSERT(details != NULL);
    CRM_ASSERT(col_count >= 5);

    details->id = col_values[0] ? atoll(col_values[0]) : 0;

    if (col_values[1]) {
        strncpy(details->name, col_values[1], sizeof(details->name) - 1);
        details->name[sizeof(details->name) - 1] = '\0';
    }

    if (col_values[2]) {
        strncpy(details->category, col_values[2], sizeof(details->category) - 1);
        details->category[sizeof(details->category) - 1] = '\0';
    } else {
        details->category[0] = '\0';
    }

    if (col_values[3]) {
        strncpy(details->description, col_values[3], sizeof(details->description) - 1);
        details->description[sizeof(details->description) - 1] = '\0';
    } else {
        details->description[0] = '\0';
    }

    details->goal_minutes = col_values[4] ? atoll(col_values[4]) : 0;
    details->found = 1;

    return CRM_OK;
}

/* Query callback for weekly total */
typedef struct {
    int64_t total_minutes;
} WeeklyTotal;

static CrmError weekly_total_callback(void *user_data, int col_count,
                                      const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    WeeklyTotal *total = (WeeklyTotal *)user_data;
    CRM_ASSERT(total != NULL);
    CRM_ASSERT(col_count >= 1);

    total->total_minutes = col_values[0] ? atoll(col_values[0]) : 0;
    return CRM_OK;
}

/* Query callback for hobby logs */
typedef struct {
    HtmlBuilder *hb;
    int count;
} HobbyLogsCtx;

static CrmError hobby_logs_callback(void *user_data, int col_count,
                                    const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    HobbyLogsCtx *ctx = (HobbyLogsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 4);

    int64_t log_id = col_values[0] ? atoll(col_values[0]) : 0;
    int64_t duration = col_values[1] ? atoll(col_values[1]) : 0;
    const char *notes = col_values[2];
    int64_t logged_at = col_values[3] ? atoll(col_values[3]) : 0;

    /* Format timestamp - NASA Rule 7: check localtime return */
    char date_str[64];
    time_t timestamp = (time_t)logged_at;
    struct tm *tm_info = localtime(&timestamp);
    if (tm_info != NULL) {
        strftime(date_str, sizeof(date_str), "%b %d, %Y %I:%M %p", tm_info);
    } else {
        strncpy(date_str, "Unknown date", sizeof(date_str) - 1);
        date_str[sizeof(date_str) - 1] = '\0';
    }

    CRM_CHECK(html_writef(ctx->hb, "<div class=\"list-item\" id=\"log-%ld\">\n", (long)log_id));
    CRM_CHECK(html_write_raw(ctx->hb, "  <div>\n"));
    CRM_CHECK(html_writef(ctx->hb, "    <span><strong>%ld minutes</strong></span>\n", (long)duration));

    if (notes && *notes) {
        CRM_CHECK(html_writef(ctx->hb, "    <span class=\"text-muted\">%s</span>\n", notes));
    }

    CRM_CHECK(html_writef(ctx->hb, "    <span class=\"text-sm text-muted\">%s</span>\n", date_str));
    CRM_CHECK(html_write_raw(ctx->hb, "  </div>\n"));

    /* Delete button */
    char delete_url[64];
    int written = snprintf(delete_url, sizeof(delete_url), "/hobbies/logs/%ld", (long)log_id);
    /* NASA Rule 7: Check snprintf return for overflow */
    if (written < 0 || (size_t)written >= sizeof(delete_url)) {
        return CRM_ERR_OVERFLOW;
    }

    CRM_CHECK(html_writef(ctx->hb,
        "  <button class=\"btn btn-sm btn-danger\" "
        "hx-delete=\"%s\" "
        "hx-target=\"#log-%ld\" "
        "hx-swap=\"outerHTML\" "
        "hx-confirm=\"Delete this log entry?\">Delete</button>\n",
        delete_url, (long)log_id));

    CRM_CHECK(html_write_raw(ctx->hb, "</div>\n"));

    ctx->count++;
    return CRM_OK;
}

CrmError handler_hobbies_new(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(&hb, "New Hobby", "/hobbies"));
    }

    CRM_CHECK(html_write_raw(&hb, "<h1>New Hobby</h1>\n"));

    CRM_CHECK(html_card_start(&hb, NULL));
    CRM_CHECK(html_form_start(&hb, "/hobbies", "POST", "#main-content", "innerHTML"));

    CRM_CHECK(html_input(&hb, "text", "name", "Name", NULL));
    CRM_CHECK(html_input(&hb, "text", "category", "Category", NULL));
    CRM_CHECK(html_textarea(&hb, "description", "Description", NULL));
    CRM_CHECK(html_input(&hb, "number", "goal_minutes_weekly", "Weekly Goal (minutes)", NULL));

    CRM_CHECK(html_write_raw(&hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(&hb, "submit", "Create Hobby", "btn-primary"));
    CRM_CHECK(html_write_raw(&hb,
        "  <a href=\"/hobbies\" class=\"btn btn-secondary\" "
        "hx-get=\"/hobbies\" hx-target=\"#main-content\">Cancel</a>\n"));
    CRM_CHECK(html_write_raw(&hb, "</div>\n"));

    CRM_CHECK(html_form_end(&hb));
    CRM_CHECK(html_card_end(&hb));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_end(&hb));
    }

    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

/*
 * Helper: Query hobby details and weekly statistics from database.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError query_hobby_data(Database *db, int64_t id, HobbyDetails *details,
                                 WeeklyTotal *weekly)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(details);
    CRM_CHECK_NULL(weekly);
    CRM_ASSERT(id > 0);

    /* Query hobby details - safe with integer ID */
    char *sql_details = sqlite3_mprintf(
        "SELECT id, name, category, description, goal_minutes_weekly "
        "FROM hobbies WHERE id = %lld", (sqlite3_int64)id);

    if (sql_details == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_query(db, sql_details, hobby_details_callback, details);
    sqlite3_free(sql_details);

    if (err != CRM_OK || !details->found) {
        return err != CRM_OK ? err : CRM_ERR_NOT_FOUND;
    }

    /* Query this week's total */
    char *sql_weekly = sqlite3_mprintf(
        "SELECT COALESCE(SUM(duration_minutes), 0) as total "
        "FROM hobby_logs "
        "WHERE hobby_id = %lld AND logged_at >= strftime('%%s', 'now', 'weekday 0', '-7 days')",
        (sqlite3_int64)id);

    if (sql_weekly == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    err = db_query(db, sql_weekly, weekly_total_callback, weekly);
    sqlite3_free(sql_weekly);

    return err;
}

/*
 * Helper: Render hobby header with name, category, goal, and description.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_hobby_header(HtmlBuilder *hb, const HobbyDetails *details,
                                     int64_t weekly_minutes)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(details);

    /* Header with name */
    CRM_CHECK(html_writef(hb, "<h1>%s</h1>\n", details->name));

    /* Category and goal badges */
    CRM_CHECK(html_write_raw(hb, "<div class=\"flex gap items-center mb-2\">\n"));

    if (details->category[0]) {
        CRM_CHECK(html_writef(hb, "  <span class=\"badge\">%s</span>\n", details->category));
    }

    if (details->goal_minutes > 0) {
        CRM_CHECK(html_writef(hb, "  <span>%ldm / %ldm goal this week</span>\n",
                             (long)weekly_minutes, (long)details->goal_minutes));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    /* Description if present */
    if (details->description[0]) {
        CRM_CHECK(html_writef(hb, "<p class=\"text-muted mb-2\">%s</p>\n", details->description));
    }

    /* Action buttons */
    CRM_CHECK(html_write_raw(hb, "<div class=\"flex gap mb-2\">\n"));
    CRM_CHECK(html_writef(hb,
        "  <a href=\"/hobbies/%ld/edit\" class=\"btn btn-secondary\" "
        "hx-get=\"/hobbies/%ld/edit\" hx-target=\"#main-content\">Edit</a>\n  ",
        (long)details->id, (long)details->id));

    /* Delete button with form fallback */
    char delete_url[64];
    int written = snprintf(delete_url, sizeof(delete_url), "/hobbies/%ld", (long)details->id);
    /* NASA Rule 7: Check snprintf return for overflow */
    if (written < 0 || (size_t)written >= sizeof(delete_url)) {
        return CRM_ERR_OVERFLOW;
    }
    CRM_CHECK(html_delete_button_with_fallback(hb, delete_url, "Delete",
                                                 "btn btn-danger", "#main-content", NULL,
                                                 "Delete this hobby?"));

    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    return CRM_OK;
}

/*
 * Helper: Render log time form card.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_hobby_log_form(HtmlBuilder *hb, int64_t hobby_id)
{
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(hobby_id > 0);

    CRM_CHECK(html_card_start(hb, "Log Time"));

    const char *csrf_token = html_get_csrf_token_for_session(hb->session_store, hb->session_id);
    if (csrf_token == NULL) {
        csrf_token = "";
    }

    CRM_CHECK(html_writef(hb,
        "<form hx-post=\"/hobbies/%ld/log\" hx-target=\"#logs\" hx-swap=\"afterbegin\">\n"
        "  <input type=\"hidden\" name=\"_csrf\" value=\"%s\">\n"
        "  <div class=\"form-group\">\n"
        "    <label>Minutes</label>\n"
        "    <input type=\"number\" name=\"duration\" placeholder=\"Minutes\" required min=\"1\">\n"
        "  </div>\n"
        "  <div class=\"form-group\">\n"
        "    <label>Notes (optional)</label>\n"
        "    <input name=\"notes\" placeholder=\"Notes (optional)\">\n"
        "  </div>\n"
        "  <button type=\"submit\" class=\"btn btn-primary\">Log</button>\n"
        "</form>\n",
        (long)hobby_id, csrf_token));

    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/*
 * Helper: Render recent activity card with hobby logs.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_hobby_recent_activity(HtmlBuilder *hb, Database *db, int64_t hobby_id)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);
    CRM_ASSERT(hobby_id > 0);

    CRM_CHECK(html_card_start(hb, "Recent Activity"));
    CRM_CHECK(html_write_raw(hb, "<div id=\"logs\">\n"));

    /* Query recent logs - bounded by LIMIT 20 (NASA Rule 1) */
    HobbyLogsCtx logs_ctx = { .hb = hb, .count = 0 };
    char *sql_logs = sqlite3_mprintf(
        "SELECT id, duration_minutes, notes, logged_at "
        "FROM hobby_logs WHERE hobby_id = %lld "
        "ORDER BY logged_at DESC LIMIT 20", (sqlite3_int64)hobby_id);

    if (sql_logs == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_query(db, sql_logs, hobby_logs_callback, &logs_ctx);
    sqlite3_free(sql_logs);

    if (err != CRM_OK) {
        return err;
    }

    if (logs_ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No activity logged yet", NULL, NULL));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/*
 * Helper: Render all hobby view sections.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_hobby_view_content(HtmlBuilder *hb, Database *db, int64_t id,
                                           const HobbyDetails *details, int64_t weekly_minutes)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(details);
    CRM_ASSERT(id > 0);

    CRM_CHECK(render_hobby_header(hb, details, weekly_minutes));
    CRM_CHECK(render_hobby_log_form(hb, id));
    CRM_CHECK(render_hobby_recent_activity(hb, db, id));

    return CRM_OK;
}

/*
 * GET /hobbies/:id - View hobby details with log form and recent activity.
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_view(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    if (extract_hobby_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid hobby ID", req);
    }

    DB_ACQUIRE(ctx, db);
    HobbyDetails details = {0};
    WeeklyTotal weekly = {0};
    CrmError err = query_hobby_data(db, id, &details, &weekly);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        int status = (err == CRM_ERR_NOT_FOUND) ? HTTP_404_NOT_FOUND : HTTP_500_INTERNAL_ERROR;
        const char *msg = (err == CRM_ERR_NOT_FOUND) ? "Hobby not found" : "Failed to query hobby";
        return http_response_error(resp, status, msg, req);
    }

    HtmlBuilder hb;
    err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_start(&hb, details.name, "/hobbies");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = render_hobby_view_content(&hb, db, id, &details, weekly.total_minutes);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_end(&hb);
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    DB_RELEASE(ctx, db);
    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

/*
 * Helper: Render edit form fields for hobby.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_edit_form_fields(HtmlBuilder *hb, int64_t id, const HobbyDetails *details)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(details);
    CRM_ASSERT(id > 0);

    char form_action[64];
    int written = snprintf(form_action, sizeof(form_action), "/hobbies/%ld", (long)id);
    if (written < 0 || (size_t)written >= sizeof(form_action)) {
        return CRM_ERR_OVERFLOW;
    }
    CRM_CHECK(html_form_start(hb, form_action, "PUT", "#main-content", "innerHTML"));

    CRM_CHECK(html_input(hb, "text", "name", "Name", details->name));
    CRM_CHECK(html_input(hb, "text", "category", "Category", details->category));
    CRM_CHECK(html_textarea(hb, "description", "Description", details->description));

    char goal_str[32] = "";
    if (details->goal_minutes > 0) {
        written = snprintf(goal_str, sizeof(goal_str), "%ld", (long)details->goal_minutes);
        if (written < 0 || (size_t)written >= sizeof(goal_str)) {
            return CRM_ERR_OVERFLOW;
        }
    }
    CRM_CHECK(html_input(hb, "number", "goal_minutes_weekly", "Weekly Goal (minutes)", goal_str));

    return CRM_OK;
}

/*
 * Helper: Render form action buttons for edit form.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_edit_form_buttons(HtmlBuilder *hb, int64_t id)
{
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(id > 0);

    CRM_CHECK(html_write_raw(hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(hb, "submit", "Save Changes", "btn-primary"));

    char cancel_url[64];
    int written = snprintf(cancel_url, sizeof(cancel_url), "/hobbies/%ld", (long)id);
    if (written < 0 || (size_t)written >= sizeof(cancel_url)) {
        return CRM_ERR_OVERFLOW;
    }
    CRM_CHECK(html_writef(hb,
        "  <a href=\"%r\" class=\"btn btn-secondary\" hx-get=\"%r\" hx-target=\"#main-content\">Cancel</a>\n",
        cancel_url, cancel_url));
    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    return CRM_OK;
}

/*
 * GET /hobbies/:id/edit - Show edit form for hobby
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_edit(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    if (extract_hobby_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid hobby ID", req);
    }

    DB_ACQUIRE(ctx, db);
    HobbyDetails details = {0};
    WeeklyTotal weekly = {0};
    CrmError err = query_hobby_data(db, id, &details, &weekly);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return (err == CRM_ERR_NOT_FOUND)
            ? http_response_not_found(resp, req)
            : http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to query hobby", req);
    }
    DB_RELEASE(ctx, db);

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(&hb, "Edit Hobby", "/hobbies"));
    }

    CRM_CHECK(html_writef(&hb, "<h1>Edit %s</h1>\n", details.name));
    CRM_CHECK(html_card_start(&hb, NULL));
    CRM_CHECK(render_edit_form_fields(&hb, id, &details));
    CRM_CHECK(render_edit_form_buttons(&hb, id));
    CRM_CHECK(html_form_end(&hb));
    CRM_CHECK(html_card_end(&hb));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_end(&hb));
    }

    return html_send(resp, &hb);
}

/*
 * Helper: Execute hobby update in database
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError execute_hobby_update(Database *db, int64_t id, const char *name,
                                      const char *category, const char *description,
                                      int64_t goal_minutes)
{
    CRM_ASSERT(db != NULL);  /* NASA Rule 5: Precondition assertion */
    CRM_ASSERT(id > 0);      /* NASA Rule 5: ID must be valid */

    char *sql = sqlite3_mprintf(
        "UPDATE hobbies SET name=%Q, category=%Q, description=%Q, "
        "goal_minutes_weekly=%lld WHERE id=%lld",
        name,
        category ? category : "",
        description ? description : "",
        (sqlite3_int64)goal_minutes,
        (sqlite3_int64)id);

    if (sql == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_exec(db, sql);
    sqlite3_free(sql);
    return err;
}

/*
 * Helper: Build redirect URL for hobby view.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError build_hobby_redirect_url(int64_t id, char *url_buf, size_t buf_size)
{
    CRM_ASSERT(id > 0);
    CRM_ASSERT(url_buf != NULL);

    int written = snprintf(url_buf, buf_size, "/hobbies/%ld", (long)id);
    if (written < 0 || (size_t)written >= buf_size) {
        return CRM_ERR_OVERFLOW;
    }

    return CRM_OK;
}

/*
 * PUT /hobbies/:id - Update hobby details.
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_update(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    if (extract_hobby_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid hobby ID", req);
    }

    const char *name, *category, *description, *csrf;
    int64_t goal_minutes;
    CRM_CHECK(parse_hobby_form(req, resp, &name, &category, &description, &goal_minutes, &csrf));

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for hobby update");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    if (!name || !*name) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Name required", req);
    }

    DB_ACQUIRE(ctx, db);
    CrmError err = execute_hobby_update(db, id, name, category, description, goal_minutes);
    DB_RELEASE(ctx, db);

    if (err != CRM_OK) {
        const char *msg = (err == CRM_ERR_ALLOC_FAILED) ? "Query allocation failed" : "Failed to update hobby";
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, msg, req);
    }

    log_info("Updated hobby id=%ld: %s", (long)id, name);

    char redirect_url[128];
    CRM_CHECK(build_hobby_redirect_url(id, redirect_url, sizeof(redirect_url)));

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", redirect_url));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }
    return http_response_redirect(resp, redirect_url);
}

/*
 * Helper: Extract CSRF token from form parameters
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError extract_csrf_from_params(const HttpRequest *req, HttpResponse *resp,
                                          const char **out_csrf)
{
    CRM_ASSERT(req != NULL);      /* NASA Rule 5: Precondition assertion */
    CRM_ASSERT(out_csrf != NULL); /* NASA Rule 5: Output pointer must be valid */

    FormParam params[8];
    size_t param_count = 0;

    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena,
                                  params, 8, &param_count));
    }

    *out_csrf = NULL;
    for (size_t i = 0; i < param_count; i++) {
        if (str_eq(params[i].key, "_csrf")) {
            *out_csrf = params[i].value;
            break;
        }
    }

    return CRM_OK;
}

/*
 * Helper: Execute hobby deletion in database
 * NASA Rule 4 compliant: < 60 lines
 * Deletes associated hobby_logs first (cascade delete)
 */
static CrmError execute_hobby_deletion(Database *db, int64_t id)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(id > 0);

    /* First delete associated hobby_logs to maintain referential integrity */
    char *logs_sql = sqlite3_mprintf("DELETE FROM hobby_logs WHERE hobby_id=%lld", (sqlite3_int64)id);
    if (logs_sql == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_exec(db, logs_sql);
    sqlite3_free(logs_sql);
    if (err != CRM_OK) {
        return err;
    }

    /* Now delete the hobby itself */
    char *sql = sqlite3_mprintf("DELETE FROM hobbies WHERE id=%lld", (sqlite3_int64)id);
    if (sql == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    err = db_exec(db, sql);
    sqlite3_free(sql);
    return err;
}

/*
 * DELETE /hobbies/:id - Delete a hobby
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_delete(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* Extract ID from path */
    int64_t id;
    if (extract_hobby_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid hobby ID", req);
    }

    /* Extract and validate CSRF token */
    const char *csrf = NULL;
    CRM_CHECK(extract_csrf_from_params(req, resp, &csrf));

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for hobby delete");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    /* Thread-safe DB access and deletion */
    DB_ACQUIRE(ctx, db);
    CrmError err = execute_hobby_deletion(db, id);
    DB_RELEASE(ctx, db);

    if (err == CRM_ERR_ALLOC_FAILED) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Query allocation failed", req);
    }
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to delete hobby", req);
    }

    log_info("Deleted hobby id=%ld", (long)id);

    /* HTTP 204 No Content for successful deletion */
    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/hobbies"));
    }
    CRM_CHECK(http_response_set_status(resp, HTTP_204_NO_CONTENT));
    return CRM_OK;
}

/* Helper: Render log entry HTML fragment with delete button */
static CrmError render_log_entry_html(HtmlBuilder *hb, int64_t log_id, int64_t duration, const char *notes)
{
    CRM_ASSERT(hb != NULL);    /* NASA Rule 5: Precondition assertion */
    CRM_ASSERT(log_id > 0);    /* NASA Rule 5: Log ID must be valid */
    CRM_ASSERT(duration > 0);  /* NASA Rule 5: Duration must be positive */

    char date_str[64];
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);

    /* NASA Rule 7: Check localtime return value */
    if (tm_info == NULL) {
        strncpy(date_str, "Unknown date", sizeof(date_str) - 1);
        date_str[sizeof(date_str) - 1] = '\0';
    } else {
        strftime(date_str, sizeof(date_str), "%b %d, %Y %I:%M %p", tm_info);
    }

    CRM_CHECK(html_writef(hb, "<div class=\"list-item\" id=\"log-%ld\">\n", (long)log_id));
    CRM_CHECK(html_write_raw(hb, "  <div>\n"));
    CRM_CHECK(html_writef(hb, "    <span><strong>%ld minutes</strong></span>\n", (long)duration));

    if (notes && *notes) {
        CRM_CHECK(html_writef(hb, "    <span class=\"text-muted\">%s</span>\n", notes));
    }

    CRM_CHECK(html_writef(hb, "    <span class=\"text-sm text-muted\">%s</span>\n", date_str));
    CRM_CHECK(html_write_raw(hb, "  </div>\n"));

    /* Delete button */
    char delete_url[64];
    int written = snprintf(delete_url, sizeof(delete_url), "/hobbies/logs/%ld", (long)log_id);
    /* NASA Rule 7: Check snprintf return for overflow */
    if (written < 0 || (size_t)written >= sizeof(delete_url)) {
        return CRM_ERR_OVERFLOW;
    }

    CRM_CHECK(html_writef(hb,
        "  <button class=\"btn btn-sm btn-danger\" "
        "hx-delete=\"%s\" "
        "hx-target=\"#log-%ld\" "
        "hx-swap=\"outerHTML\" "
        "hx-confirm=\"Delete this log entry?\">Delete</button>\n",
        delete_url, (long)log_id));

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    return CRM_OK;
}

/*
 * Helper: Parse and validate log form data from request.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError parse_log_form(const HttpRequest *req, HttpResponse *resp,
                                const char **out_duration_str, const char **out_notes,
                                const char **out_csrf)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(out_duration_str);
    CRM_CHECK_NULL(out_notes);
    CRM_CHECK_NULL(out_csrf);

    FormParam params[8];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena, params, 8, &param_count));
    }

    *out_duration_str = NULL;
    *out_notes = NULL;
    *out_csrf = NULL;

    for (size_t i = 0; i < param_count; i++) {
        if (str_eq(params[i].key, "duration")) *out_duration_str = params[i].value;
        else if (str_eq(params[i].key, "notes")) *out_notes = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) *out_csrf = params[i].value;
    }

    return CRM_OK;
}

/*
 * POST /hobbies/:id/log - Log time for a hobby activity.
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_log(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    if (extract_hobby_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid hobby ID", req);
    }

    const char *duration_str, *notes, *csrf;
    CRM_CHECK(parse_log_form(req, resp, &duration_str, &notes, &csrf));

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for hobby log");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    if (!duration_str || !*duration_str) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Duration required", req);
    }

    int64_t duration;
    if (str_parse_int64(duration_str, &duration) != CRM_OK || duration <= 0 || duration > 1440) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid duration", req);
    }

    DB_ACQUIRE(ctx, db);
    int64_t log_id;
    CrmError err = db_hobby_log(db, id, (int)duration, notes, &log_id);
    DB_RELEASE(ctx, db);

    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to log time", req);
    }

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));
    CRM_CHECK(render_log_entry_html(&hb, log_id, duration, notes));

    log_info("Logged %ld minutes for hobby id=%ld (log_id=%ld)", (long)duration, (long)id, (long)log_id);
    return html_send_fragment(resp, &hb);
}

/*
 * Helper: Query and render weekly statistics for a hobby.
 * NASA Rule 4 compliant: < 60 lines
 */
static CrmError render_stats_weekly_card(HtmlBuilder *hb, Database *db, int64_t hobby_id)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);
    CRM_ASSERT(hobby_id > 0);

    CRM_CHECK(html_card_start(hb, "Weekly Statistics"));

    /* Query this week's total */
    WeeklyTotal weekly = {0};
    char *sql_weekly = sqlite3_mprintf(
        "SELECT COALESCE(SUM(duration_minutes), 0) as total "
        "FROM hobby_logs "
        "WHERE hobby_id = %lld AND logged_at >= strftime('%%s', 'now', 'weekday 0', '-7 days')",
        (sqlite3_int64)hobby_id);

    if (sql_weekly == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_query(db, sql_weekly, weekly_total_callback, &weekly);
    sqlite3_free(sql_weekly);

    if (err != CRM_OK) {
        return err;
    }

    /* Render time stats */
    int hours = (int)(weekly.total_minutes / 60);
    int minutes = (int)(weekly.total_minutes % 60);

    CRM_CHECK(html_write_raw(hb, "<div class=\"flex justify-between items-center py-1\">\n"));
    CRM_CHECK(html_write_raw(hb, "  <span><strong>This Week</strong></span>\n"));

    if (hours > 0) {
        CRM_CHECK(html_writef(hb, "  <span>%dh %dm</span>\n", hours, minutes));
    } else {
        CRM_CHECK(html_writef(hb, "  <span>%dm</span>\n", minutes));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/*
 * GET /hobbies/:id/stats - Display hobby statistics.
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_stats(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* Extract ID from path */
    int64_t id;
    if (extract_hobby_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid hobby ID", req);
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Initialize HTML builder */
    HtmlBuilder hb;
    CrmError err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return err;
    }

    /* Start layout if not HTMX request */
    if (!req->is_htmx) {
        err = html_layout_start(&hb, "Hobby Statistics", "/hobbies");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    /* Render stats sections */
    CRM_CHECK(html_write_raw(&hb, "<h1>Hobby Statistics</h1>\n"));

    err = render_stats_weekly_card(&hb, db, id);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to query stats", req);
    }

    /* End layout if not HTMX request */
    if (!req->is_htmx) {
        err = html_layout_end(&hb);
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    DB_RELEASE(ctx, db);

    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

/*
 * DELETE /hobbies/logs/:id - Delete a hobby log entry
 * NASA Rule 4 compliant: < 60 lines
 */
CrmError handler_hobbies_log_delete(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    HobbiesCtx *ctx = (HobbiesCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* Extract log ID from path */
    int64_t log_id;
    if (extract_hobby_log_id(req->path, &log_id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid log ID", req);
    }

    /* Extract and validate CSRF token */
    const char *csrf = NULL;
    CRM_CHECK(extract_csrf_from_params(req, resp, &csrf));

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for hobby log delete");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Delete the log entry */
    char *sql = sqlite3_mprintf("DELETE FROM hobby_logs WHERE id=%lld", (sqlite3_int64)log_id);
    if (sql == NULL) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Query allocation failed", req);
    }

    CrmError err = db_exec(db, sql);
    sqlite3_free(sql);
    DB_RELEASE(ctx, db);

    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to delete log entry", req);
    }

    log_info("Deleted hobby log id=%ld", (long)log_id);

    /* Return empty response - HTMX will remove the element */
    CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
    return CRM_OK;
}

CrmError hobbies_register_routes(HttpServer *server, HobbiesCtx *ctx)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(ctx);

    HttpRoute routes[] = {
        { HTTP_GET, "/hobbies", handler_hobbies_list, ctx },
        { HTTP_GET, "/hobbies/new", handler_hobbies_new, ctx },
        { HTTP_POST, "/hobbies", handler_hobbies_create, ctx },
        { HTTP_GET, "/hobbies/:id/edit", handler_hobbies_edit, ctx },
        { HTTP_GET, "/hobbies/:id/stats", handler_hobbies_stats, ctx },
        { HTTP_POST, "/hobbies/:id/log", handler_hobbies_log, ctx },
        { HTTP_DELETE, "/hobbies/logs/:id", handler_hobbies_log_delete, ctx },
        { HTTP_GET, "/hobbies/:id", handler_hobbies_view, ctx },
        { HTTP_PUT, "/hobbies/:id", handler_hobbies_update, ctx },
        { HTTP_DELETE, "/hobbies/:id", handler_hobbies_delete, ctx },
    };

    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        CRM_CHECK(http_server_add_route(server, &routes[i]));
    }

    return CRM_OK;
}
