/*
 * LifeCRM - Work/Projects Handler
 *
 * Project and task management.
 * Thread Safety: Uses db_pool_acquire/release in multi-threaded mode.
 */

#include "handlers/work.h"
#include "auth/middleware.h"
#include "render/html.h"
#include "http/parser.h"
#include "util/log.h"
#include "util/string.h"

#include <string.h>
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

/* Query callback context for single project view (defined early for forward use) */
typedef struct {
    char name[256];
    char description[4097];
    char status[32];
    char priority[16];
    char due_at[32];
    int found;
} ProjectViewData;

/* Forward declaration for fetch_project_data */
static CrmError fetch_project_data(Database *db, int64_t project_id,
                                   ProjectViewData *out_data);

/* Query callback context for project listing */
typedef struct {
    HtmlBuilder *hb;
    int count;
} ProjectListCtx;

/* Callback for rendering project list items */
static CrmError project_list_callback(void *user_data, int col_count,
                                      const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    ProjectListCtx *ctx = (ProjectListCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 4);
    CRM_ASSERT(ctx->hb != NULL);  /* NASA Rule 5: second assertion */

    /* Extract columns: id, name, description, status */
    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *name = col_values[1] ? col_values[1] : "";
    const char *description = col_values[2];
    (void)col_values[3]; /* status column not used in rendering */

    /* Render project item */
    CRM_CHECK(html_writef(ctx->hb,
        "<div class=\"list-item\" id=\"project-%l\">\n"
        "  <div>\n"
        "    <strong>%s</strong>\n",
        id, name));

    if (description && *description) {
        CRM_CHECK(html_writef(ctx->hb, "    <div class=\"text-sm text-muted\">%s</div>\n", description));
    }

    CRM_CHECK(html_writef(ctx->hb,
        "  </div>\n"
        "  <a href=\"/work/%l\" class=\"btn btn-sm btn-secondary\" "
        "hx-get=\"/work/%l\" hx-target=\"#main-content\">View</a>\n"
        "</div>\n",
        id, id));

    ctx->count++;
    return CRM_OK;
}

/* Query callback context for task listing */
typedef struct {
    HtmlBuilder *hb;
    int count;
} TaskListCtx;

/* Callback for rendering today's tasks */
static CrmError task_list_callback(void *user_data, int col_count,
                                   const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    TaskListCtx *ctx = (TaskListCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 4);
    CRM_ASSERT(ctx->hb != NULL);  /* NASA Rule 5: second assertion */

    /* Extract columns: task_id, title, done, project_name */
    int64_t task_id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *title = col_values[1] ? col_values[1] : "";
    int done = col_values[2] ? atoi(col_values[2]) : 0;
    const char *project_name = col_values[3];

    /* Render task item */
    CRM_CHECK(html_write_raw(ctx->hb, "<div class=\"list-item\">\n  <label>\n"));

    const char *csrf_json = html_get_csrf_json(ctx->hb);
    CRM_ASSERT(csrf_json != NULL);  /* NASA Rule 7: NULL check before use */
    CRM_CHECK(html_writef(ctx->hb,
        "    <input type=\"checkbox\"%s hx-post=\"/work/tasks/%l/toggle\" "
        "hx-vals='%r' hx-target=\"closest .list-item\" hx-swap=\"outerHTML\">\n"
        "    %s\n",
        done ? " checked" : "", task_id, csrf_json, title));

    CRM_CHECK(html_write_raw(ctx->hb, "  </label>\n"));

    if (project_name && *project_name) {
        CRM_CHECK(html_writef(ctx->hb, "  <span class=\"text-sm text-muted\">%s</span>\n", project_name));
    }

    CRM_CHECK(html_write_raw(ctx->hb, "</div>\n"));

    ctx->count++;
    return CRM_OK;
}

/*
 * Helper: Render active projects section
 * NASA Rule 4: < 60 lines
 */
static CrmError render_active_projects(HtmlBuilder *hb, Database *db)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    CRM_CHECK(html_card_start(hb, "Active Projects"));

    ProjectListCtx project_ctx = { .hb = hb, .count = 0 };
    const char *project_sql =
        "SELECT id, name, description, status FROM projects "
        "WHERE status = 'active' ORDER BY priority DESC, updated_at DESC LIMIT 50";
    CrmError err = db_query(db, project_sql, project_list_callback, &project_ctx);

    if (err != CRM_OK || project_ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No active projects", NULL, NULL));
    }

    CRM_CHECK(html_card_end(hb));
    CRM_ASSERT(project_ctx.count >= 0);  /* NASA Rule 5: postcondition */
    return CRM_OK;
}

/*
 * Helper: Render today's tasks section
 * NASA Rule 4: < 60 lines
 */
static CrmError render_todays_tasks(HtmlBuilder *hb, Database *db)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    CRM_CHECK(html_card_start(hb, "Today's Tasks"));

    TaskListCtx task_ctx = { .hb = hb, .count = 0 };
    const char *task_sql =
        "SELECT t.id, t.title, t.done, p.name "
        "FROM tasks t "
        "LEFT JOIN projects p ON t.project_id = p.id "
        "WHERE t.done = 0 AND (t.due_at <= strftime('%s', 'now', 'start of day', '+1 day') "
        "OR t.due_at IS NULL) "
        "ORDER BY t.priority DESC, t.created_at ASC LIMIT 50";
    CrmError err = db_query(db, task_sql, task_list_callback, &task_ctx);

    if (err != CRM_OK || task_ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No tasks due today", NULL, NULL));
    }

    CRM_CHECK(html_card_end(hb));
    CRM_ASSERT(task_ctx.count >= 0);  /* NASA Rule 5: postcondition */
    return CRM_OK;
}

/*
 * Helper: Render work list page header
 * NASA Rule 4: < 60 lines
 */
static CrmError render_work_list_header(HtmlBuilder *hb)
{
    CRM_ASSERT(hb != NULL);

    return html_write_raw(hb,
        "<div class=\"flex justify-between items-center mb-2\">\n"
        "  <h1>Projects & Tasks</h1>\n"
        "  <button class=\"btn btn-primary\" hx-get=\"/work/new\" hx-target=\"#work-content\">"
        "New Project</button>\n"
        "</div>\n");
}

/*
 * Helper: Render work list content sections
 * NASA Rule 4: < 60 lines
 */
static CrmError render_work_list_content(HtmlBuilder *hb, Database *db)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    CRM_CHECK(render_work_list_header(hb));
    CRM_CHECK(html_write_raw(hb, "<div id=\"work-content\" class=\"grid grid-2\">\n"));
    CRM_CHECK(render_active_projects(hb, db));
    CRM_CHECK(render_todays_tasks(hb, db));
    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    return CRM_OK;
}

/*
 * Handler: List projects and today's tasks overview
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_list(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return err;
    }

    if (!req->is_htmx) {
        err = html_layout_start(&hb, "Work", "/work");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = render_work_list_content(&hb, db);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_end(&hb);
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

/*
 * Handler: Show new project form
 * NASA Rule 4: < 60 lines
 */
CrmError handler_work_new(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(&hb, "New Project", "/work"));
    }

    CRM_CHECK(html_write_raw(&hb, "<h1>New Project</h1>\n"));
    CRM_CHECK(html_card_start(&hb, NULL));
    CRM_CHECK(html_form_start(&hb, "/work", "POST", NULL, NULL));

    CRM_CHECK(html_input(&hb, "text", "name", "Project Name", NULL));
    CRM_CHECK(html_textarea(&hb, "description", "Description", NULL));
    CRM_CHECK(html_input(&hb, "number", "priority", "Priority (0-5)", "1"));
    CRM_CHECK(html_input(&hb, "datetime-local", "due_at", "Due Date", NULL));

    CRM_CHECK(html_write_raw(&hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(&hb, "submit", "Create Project", "btn-primary"));
    CRM_CHECK(html_write_raw(&hb,
        "  <a href=\"/work\" class=\"btn btn-secondary\" "
        "hx-get=\"/work\" hx-target=\"#main-content\">Cancel</a>\n"));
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
 * Helper: Parse project ID from /work/:id/edit path
 * NASA Rule 4: < 60 lines
 */
static CrmError parse_project_id(const char *path, int64_t *out_id)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(out_id != NULL);

    if (strncmp(path, "/work/", 6) != 0) {
        return CRM_ERR_INVALID_ARG;
    }

    const char *id_str = path + 6;
    if (str_parse_int64(id_str, out_id) != CRM_OK || *out_id <= 0) {
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Helper: Render project edit form
 * NASA Rule 4: < 60 lines
 */
static CrmError render_project_edit_form(HtmlBuilder *hb, int64_t project_id,
                                         const ProjectViewData *proj_data)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(project_id > 0);
    CRM_ASSERT(proj_data != NULL);

    CRM_CHECK(html_writef(hb, "<h1>Edit Project</h1>\n"));
    CRM_CHECK(html_card_start(hb, NULL));

    char form_action[64];
    int n = snprintf(form_action, sizeof(form_action), "/work/%ld", (long)project_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(form_action));

    CRM_CHECK(html_form_start(hb, form_action, "PUT", NULL, NULL));
    CRM_CHECK(html_input(hb, "text", "name", "Project Name", proj_data->name));
    CRM_CHECK(html_textarea(hb, "description", "Description", proj_data->description));

    /* Status dropdown */
    CRM_CHECK(html_write_raw(hb, "<label>Status\n"));
    CRM_CHECK(html_writef(hb, "<select name=\"status\" required>\n"));
    const char *status = proj_data->status[0] ? proj_data->status : "active";
    CRM_CHECK(html_writef(hb, "<option value=\"active\"%s>Active</option>\n",
        str_eq(status, "active") ? " selected" : ""));
    CRM_CHECK(html_writef(hb, "<option value=\"paused\"%s>Paused</option>\n",
        str_eq(status, "paused") ? " selected" : ""));
    CRM_CHECK(html_writef(hb, "<option value=\"completed\"%s>Completed</option>\n",
        str_eq(status, "completed") ? " selected" : ""));
    CRM_CHECK(html_write_raw(hb, "</select>\n</label>\n"));

    CRM_CHECK(html_input(hb, "number", "priority", "Priority (0-5)",
        proj_data->priority[0] ? proj_data->priority : NULL));
    CRM_CHECK(html_input(hb, "datetime-local", "due_at", "Due Date",
        proj_data->due_at[0] ? proj_data->due_at : NULL));

    CRM_CHECK(html_write_raw(hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(hb, "submit", "Save Changes", "btn-primary"));

    char cancel_url[64];
    n = snprintf(cancel_url, sizeof(cancel_url), "/work/%ld", (long)project_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(cancel_url));

    CRM_CHECK(html_writef(hb,
        "  <a href=\"%s\" class=\"btn btn-secondary\" "
        "hx-get=\"%s\" hx-target=\"#main-content\">Cancel</a>\n",
        cancel_url, cancel_url));

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    CRM_CHECK(html_form_end(hb));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/*
 * Handler: Show edit project form
 * NASA Rule 4: < 60 lines
 */
CrmError handler_work_edit(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* Extract ID from path: /work/:id/edit */
    int64_t id;
    if (parse_project_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid project ID", req);
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Fetch project data */
    ProjectViewData proj_data;
    CrmError err = fetch_project_data(db, id, &proj_data);
    if (err != CRM_OK || !proj_data.found) {
        DB_RELEASE(ctx, db);
        return http_response_not_found(resp, req);
    }

    /* Build HTML response */
    HtmlBuilder hb;
    err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_start(&hb, "Edit Project", "/work");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = render_project_edit_form(&hb, id, &proj_data);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_end(&hb);
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

/*
 * Helper: Parse project form parameters
 * NASA Rule 4: < 60 lines
 */
static CrmError parse_project_form(FormParam *params, size_t param_count,
                                   const char **out_name, const char **out_description,
                                   const char **out_priority, const char **out_due_at,
                                   const char **out_csrf)
{
    CRM_ASSERT(params != NULL);
    CRM_ASSERT(out_name != NULL);
    CRM_ASSERT(out_description != NULL);
    CRM_ASSERT(out_csrf != NULL);

    *out_name = NULL;
    *out_description = NULL;
    *out_priority = NULL;
    *out_due_at = NULL;
    *out_csrf = NULL;

    for (size_t i = 0; i < param_count && i < 8; i++) {
        if (str_eq(params[i].key, "name")) *out_name = params[i].value;
        else if (str_eq(params[i].key, "description")) *out_description = params[i].value;
        else if (str_eq(params[i].key, "priority")) *out_priority = params[i].value;
        else if (str_eq(params[i].key, "due_at")) *out_due_at = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) *out_csrf = params[i].value;
    }

    return CRM_OK;
}

/*
 * Helper: Validate project form data
 * NASA Rule 4: < 60 lines
 */
static CrmError validate_project_form(const char *name, const char *description)
{
    CRM_ASSERT(name != NULL);

    if (!*name) {
        return CRM_ERR_INVALID_ARG;
    }

    if (strlen(name) > 255) {
        return CRM_ERR_OVERFLOW;
    }

    if (description && strlen(description) > 4096) {
        return CRM_ERR_OVERFLOW;
    }

    return CRM_OK;
}

/*
 * Helper: Execute project insertion in database
 * NASA Rule 4: < 60 lines
 */
static CrmError execute_project_insert(Database *db, const char *name,
                                       const char *description, const char *priority,
                                       const char *due_at, int64_t *out_id)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(name != NULL);
    CRM_ASSERT(out_id != NULL);

    int priority_val = priority ? atoi(priority) : 1;
    char *query = sqlite3_mprintf(
        "INSERT INTO projects (name, description, priority, due_at, created_at, updated_at) "
        "VALUES (%Q, %Q, %d, %Q, strftime('%%s','now'), strftime('%%s','now'))",
        name,
        (description && *description) ? description : NULL,
        priority_val,
        (due_at && *due_at) ? due_at : NULL);

    if (query == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_exec(db, query);
    sqlite3_free(query);

    if (err == CRM_OK) {
        *out_id = db_last_insert_id(db);
    }

    return err;
}

/*
 * Helper: Validate and parse project create form
 * NASA Rule 4: < 60 lines
 */
static CrmError validate_and_parse_project_create(const HttpRequest *req, HttpResponse *resp,
                                                    WorkCtx *ctx, const char **out_name,
                                                    const char **out_description,
                                                    const char **out_priority, const char **out_due_at)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(out_name != NULL);

    FormParam params[8];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena, params, 8, &param_count));
    }

    const char *csrf;
    CRM_CHECK(parse_project_form(params, param_count, out_name, out_description,
                                 out_priority, out_due_at, &csrf));

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for project create");
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Helper: Send HTMX or standard redirect response
 * NASA Rule 4: < 60 lines
 */
static CrmError send_redirect_response(const HttpRequest *req, HttpResponse *resp, const char *path)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(path != NULL);

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", path));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }
    return http_response_redirect(resp, path);
}

/*
 * Handler: Create new project
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_create(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    const char *name, *description, *priority, *due_at;
    CrmError err = validate_and_parse_project_create(req, resp, ctx, &name, &description,
                                                       &priority, &due_at);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    if (!name) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Name required", req);
    }

    CrmError validate_err = validate_project_form(name, description);
    if (validate_err == CRM_ERR_OVERFLOW) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Input too long", req);
    }
    if (validate_err != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid input", req);
    }

    DB_ACQUIRE(ctx, db);
    int64_t id = 0;
    err = execute_project_insert(db, name, description, priority, due_at, &id);
    DB_RELEASE(ctx, db);

    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to create project", req);
    }

    log_info("Created project: %s (id=%ld)", name, (long)id);
    return send_redirect_response(req, resp, "/work");
}

/* Query callback context for project view tasks */
typedef struct {
    HtmlBuilder *hb;
    int64_t project_id;
    int count;
} ProjectTasksCtx;

/* Query callback context for single task view */
typedef struct {
    int64_t task_id;
    char title[256];
    char description[4097];
    char due_at[32];
    int done;
    int found;
} TaskViewData;

/* Callback for capturing project data */
static CrmError project_view_callback(void *user_data, int col_count,
                                      const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    ProjectViewData *pd = (ProjectViewData *)user_data;
    CRM_ASSERT(pd != NULL);
    CRM_ASSERT(col_count >= 6);

    strncpy(pd->name, col_values[1] ? col_values[1] : "Untitled", sizeof(pd->name) - 1);
    pd->name[sizeof(pd->name) - 1] = '\0';

    if (col_values[2]) {
        strncpy(pd->description, col_values[2], sizeof(pd->description) - 1);
        pd->description[sizeof(pd->description) - 1] = '\0';
    } else {
        pd->description[0] = '\0';
    }

    strncpy(pd->status, col_values[3] ? col_values[3] : "active", sizeof(pd->status) - 1);
    pd->status[sizeof(pd->status) - 1] = '\0';

    if (col_values[4]) {
        strncpy(pd->priority, col_values[4], sizeof(pd->priority) - 1);
        pd->priority[sizeof(pd->priority) - 1] = '\0';
    } else {
        pd->priority[0] = '\0';
    }

    if (col_values[5]) {
        strncpy(pd->due_at, col_values[5], sizeof(pd->due_at) - 1);
        pd->due_at[sizeof(pd->due_at) - 1] = '\0';
    } else {
        pd->due_at[0] = '\0';
    }

    pd->found = 1;
    return CRM_OK;
}

/* Callback for capturing task data */
static CrmError task_view_callback(void *user_data, int col_count,
                                   const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    TaskViewData *td = (TaskViewData *)user_data;
    CRM_ASSERT(td != NULL);
    CRM_ASSERT(col_count >= 5);

    td->task_id = col_values[0] ? atoll(col_values[0]) : 0;

    strncpy(td->title, col_values[1] ? col_values[1] : "", sizeof(td->title) - 1);
    td->title[sizeof(td->title) - 1] = '\0';

    if (col_values[2]) {
        strncpy(td->description, col_values[2], sizeof(td->description) - 1);
        td->description[sizeof(td->description) - 1] = '\0';
    } else {
        td->description[0] = '\0';
    }

    td->done = col_values[3] ? atoi(col_values[3]) : 0;

    if (col_values[4]) {
        strncpy(td->due_at, col_values[4], sizeof(td->due_at) - 1);
        td->due_at[sizeof(td->due_at) - 1] = '\0';
    } else {
        td->due_at[0] = '\0';
    }

    td->found = 1;
    return CRM_OK;
}

/* Callback for rendering project tasks */
static CrmError project_tasks_callback(void *user_data, int col_count,
                                       const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    ProjectTasksCtx *ctx = (ProjectTasksCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(col_count >= 6);
    CRM_ASSERT(ctx->hb != NULL);  /* NASA Rule 5: second assertion */

    /* Extract columns: id, title, description, done, priority, due_at */
    int64_t task_id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *title = col_values[1] ? col_values[1] : "";
    const char *description = col_values[2];
    int done = col_values[3] ? atoi(col_values[3]) : 0;
    (void)col_values[4]; /* priority not displayed here */
    (void)col_values[5]; /* due_at not displayed here */

    /* Render task item with checkbox and delete button */
    CRM_CHECK(html_write_raw(ctx->hb, "    <div class=\"list-item\">\n      <label>\n"));

    const char *csrf_json = html_get_csrf_json(ctx->hb);
    CRM_ASSERT(csrf_json != NULL);  /* NASA Rule 7: NULL check before use */
    CRM_CHECK(html_writef(ctx->hb,
        "        <input type=\"checkbox\"%s hx-post=\"/work/tasks/%l/toggle\" "
        "hx-vals='%r' hx-target=\"closest .list-item\" hx-swap=\"outerHTML\">\n"
        "        <span%s>%s</span>\n",
        done ? " checked" : "", task_id, csrf_json,
        done ? " class=\"task-done\"" : "",
        title));

    CRM_CHECK(html_write_raw(ctx->hb, "      </label>\n"));

    if (description && *description) {
        CRM_CHECK(html_writef(ctx->hb,
            "      <div class=\"text-sm text-muted\">%s</div>\n", description));
    }

    /* Edit and Delete buttons */
    CRM_CHECK(html_write_raw(ctx->hb, "      <div class=\"flex gap-1\">\n"));

    char edit_url[64];
    int n = snprintf(edit_url, sizeof(edit_url), "/work/tasks/%ld/edit", (long)task_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(edit_url));
    CRM_CHECK(html_writef(ctx->hb,
        "        <button class=\"btn btn-sm btn-secondary\" hx-get=\"%s\" "
        "hx-target=\"#main-content\">Edit</button>\n",
        edit_url));

    CRM_CHECK(html_write_raw(ctx->hb, "        "));
    char task_url[64];
    snprintf(task_url, sizeof(task_url), "/work/tasks/%ld", (long)task_id);
    CRM_CHECK(html_delete_button_with_fallback(ctx->hb, task_url, "Delete",
                                                 "btn btn-sm btn-danger",
                                                 "closest .list-item", "outerHTML",
                                                 "Delete this task?"));

    CRM_CHECK(html_write_raw(ctx->hb, "      </div>\n"));
    CRM_CHECK(html_write_raw(ctx->hb, "    </div>\n"));

    ctx->count++;
    return CRM_OK;
}

/*
 * Helper: Render project header (title)
 * NASA Rule 4: < 60 lines
 */
static CrmError render_project_header(HtmlBuilder *hb, const char *project_name)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(project_name != NULL);

    return html_writef(hb, "<h1>%s</h1>\n", project_name);
}

/*
 * Helper: Render project info card with description, status, and action buttons
 * NASA Rule 4: < 60 lines
 */
static CrmError render_project_info_card(HtmlBuilder *hb, const ProjectViewData *proj_data,
                                         int64_t project_id)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(proj_data != NULL);
    CRM_ASSERT(project_id > 0);

    /* Project info card start */
    CRM_CHECK(html_write_raw(hb, "<div class=\"card mb-2\">\n"));

    /* Optional description */
    if (proj_data->description[0]) {
        CRM_CHECK(html_writef(hb, "  <p>%s</p>\n", proj_data->description));
    }

    /* Status, priority, and due date badges */
    CRM_CHECK(html_writef(hb,
        "  <div class=\"flex gap-1\">\n"
        "    <span class=\"badge\">%s</span>\n",
        proj_data->status));

    if (proj_data->priority[0]) {
        CRM_CHECK(html_writef(hb, "    <span class=\"badge\">Priority: %s</span>\n", proj_data->priority));
    }

    if (proj_data->due_at[0]) {
        CRM_CHECK(html_writef(hb, "    <span class=\"badge\">Due: %s</span>\n", proj_data->due_at));
    }

    CRM_CHECK(html_write_raw(hb, "  </div>\n"));

    /* Action buttons */
    CRM_CHECK(html_writef(hb,
        "  <div class=\"flex gap-1 mt-2\">\n"
        "    <button class=\"btn btn-sm btn-secondary\" hx-get=\"/work/%l/edit\" hx-target=\"#main-content\">Edit</button>\n"
        "    ",
        project_id));

    char archive_url[64];
    int n = snprintf(archive_url, sizeof(archive_url), "/work/%ld", (long)project_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(archive_url));
    CRM_CHECK(html_delete_button_with_fallback(hb, archive_url, "Archive",
                                                 "btn btn-sm btn-warning", NULL, NULL,
                                                 "Archive this project?"));

    CRM_CHECK(html_write_raw(hb, "    "));

    char delete_url[80];
    n = snprintf(delete_url, sizeof(delete_url), "/work/%ld/permanent", (long)project_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(delete_url));
    CRM_CHECK(html_delete_button_with_fallback(hb, delete_url, "Delete",
                                                 "btn btn-sm btn-danger", NULL, NULL,
                                                 "Permanently delete this project?"));

    CRM_CHECK(html_write_raw(hb,
        "  </div>\n"
        "</div>\n"));

    return CRM_OK;
}

/*
 * Helper: Render form to add new task
 * NASA Rule 4: < 60 lines
 */
static CrmError render_add_task_form(HtmlBuilder *hb, int64_t project_id)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(project_id > 0);

    const char *csrf_token = html_get_csrf_token_for_session(hb->session_store, hb->session_id);
    if (csrf_token == NULL) {
        csrf_token = "";
    }

    CRM_CHECK(html_writef(hb,
        "  <form hx-post=\"/work/%l/tasks\" hx-target=\"#task-list\" "
        "hx-swap=\"beforeend\" class=\"mb-2\">\n"
        "    <input type=\"hidden\" name=\"_csrf\" value=\"%r\">\n"
        "    <div class=\"flex gap-1\">\n"
        "      <input type=\"text\" name=\"title\" placeholder=\"New task...\" "
        "class=\"flex-1\" required>\n"
        "      <button type=\"submit\" class=\"btn btn-primary\">Add</button>\n"
        "    </div>\n"
        "  </form>\n",
        project_id, csrf_token));

    return CRM_OK;
}

/*
 * Helper: Render task list for project
 * NASA Rule 4: < 60 lines
 */
static CrmError render_task_list(HtmlBuilder *hb, Database *db, int64_t project_id)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(project_id > 0);

    /* Task list container start */
    CRM_CHECK(html_write_raw(hb, "  <div id=\"task-list\">\n"));

    /* Query tasks for project */
    ProjectTasksCtx task_ctx = { .hb = hb, .project_id = project_id, .count = 0 };
    char *tasks_query = sqlite3_mprintf(
        "SELECT id, title, description, done, priority, due_at "
        "FROM tasks WHERE project_id = %lld "
        "ORDER BY done ASC, priority DESC, created_at ASC", (sqlite3_int64)project_id);

    if (tasks_query == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_query(db, tasks_query, project_tasks_callback, &task_ctx);
    sqlite3_free(tasks_query);
    CRM_CHECK(err);

    /* Empty state if no tasks */
    if (task_ctx.count == 0) {
        CRM_CHECK(html_write_raw(hb, "    <p class=\"text-muted\">No tasks yet</p>\n"));
    }

    /* Task list container end */
    CRM_CHECK(html_write_raw(hb, "  </div>\n"));

    return CRM_OK;
}

/*
 * Helper: Fetch project data from database
 * NASA Rule 4: < 60 lines
 */
static CrmError fetch_project_data(Database *db, int64_t project_id,
                                   ProjectViewData *out_data)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(project_id > 0);
    CRM_ASSERT(out_data != NULL);

    /* Query for project details using safe SQL construction */
    char *project_query = sqlite3_mprintf(
        "SELECT id, name, description, status, priority, due_at "
        "FROM projects WHERE id = %lld", (sqlite3_int64)project_id);

    if (project_query == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    /* Initialize output data */
    out_data->name[0] = '\0';
    out_data->description[0] = '\0';
    out_data->status[0] = '\0';
    out_data->priority[0] = '\0';
    out_data->due_at[0] = '\0';
    out_data->found = 0;

    CrmError err = db_query(db, project_query, project_view_callback, out_data);
    sqlite3_free(project_query);

    return err;
}

/*
 * Helper: Render tasks card section (header, form, list)
 * NASA Rule 4: < 60 lines
 */
static CrmError render_tasks_card(HtmlBuilder *hb, Database *db, int64_t project_id)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(project_id > 0);

    /* Tasks card start */
    CRM_CHECK(html_write_raw(hb, "<div class=\"card\">\n  <h2>Tasks</h2>\n"));

    /* Add task form */
    CRM_CHECK(render_add_task_form(hb, project_id));

    /* Task list */
    CRM_CHECK(render_task_list(hb, db, project_id));

    /* Tasks card end */
    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    return CRM_OK;
}

/*
 * Helper: Render all project view components
 * NASA Rule 4: < 60 lines
 */
static CrmError render_project_view_components(HtmlBuilder *hb, Database *db,
                                                const ProjectViewData *proj_data, int64_t id)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(proj_data != NULL);
    CRM_ASSERT(id > 0);

    CRM_CHECK(render_project_header(hb, proj_data->name));
    CRM_CHECK(render_project_info_card(hb, proj_data, id));
    CRM_CHECK(render_tasks_card(hb, db, id));

    return CRM_OK;
}

/*
 * Helper: Build and send project view HTML response
 * NASA Rule 4: < 60 lines
 */
static CrmError build_and_send_project_view(const HttpRequest *req, HttpResponse *resp,
                                              WorkCtx *ctx, Database *db,
                                              const ProjectViewData *proj_data, int64_t id)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(proj_data != NULL);

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(&hb, proj_data->name, "/work"));
    }

    CRM_CHECK(render_project_view_components(&hb, db, proj_data, id));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_end(&hb));
    }

    return html_send(resp, &hb);
}

/*
 * Handler: View single project with tasks
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_view(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    if (parse_project_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid project ID", req);
    }

    DB_ACQUIRE(ctx, db);

    ProjectViewData proj_data;
    CrmError err = fetch_project_data(db, id, &proj_data);
    if (err != CRM_OK || !proj_data.found) {
        DB_RELEASE(ctx, db);
        return http_response_not_found(resp, req);
    }

    err = build_and_send_project_view(req, resp, ctx, db, &proj_data, id);
    DB_RELEASE(ctx, db);
    return err;
}

/* Helper: Execute project update in database */
static CrmError execute_project_update(Database *db, int64_t id, const char *name,
                                       const char *description, const char *status,
                                       const char *priority, const char *due_at)
{
    char *query = sqlite3_mprintf(
        "UPDATE projects SET name=%Q, description=%Q, status=%Q, "
        "priority=%d, due_at=%Q, updated_at=strftime('%%s','now') WHERE id=%lld",
        name, (description && *description) ? description : "",
        (status && *status) ? status : "active",
        priority ? atoi(priority) : 1,
        (due_at && *due_at) ? due_at : NULL,
        (sqlite3_int64)id);

    if (query == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_exec(db, query);
    int changes = db_changes(db);
    sqlite3_free(query);

    if (err != CRM_OK) return err;
    return (changes == 0) ? CRM_ERR_NOT_FOUND : CRM_OK;
}

/*
 * Helper: Parse project update form parameters (includes status)
 * NASA Rule 4: < 60 lines
 */
static CrmError parse_project_update_form(FormParam *params, size_t param_count,
                                          const char **out_name, const char **out_description,
                                          const char **out_status, const char **out_priority,
                                          const char **out_due_at, const char **out_csrf)
{
    CRM_ASSERT(params != NULL);
    CRM_ASSERT(out_name != NULL);
    CRM_ASSERT(out_description != NULL);
    CRM_ASSERT(out_status != NULL);

    *out_name = NULL;
    *out_description = NULL;
    *out_status = NULL;
    *out_priority = NULL;
    *out_due_at = NULL;
    *out_csrf = NULL;

    for (size_t i = 0; i < param_count && i < 8; i++) {
        if (str_eq(params[i].key, "name")) *out_name = params[i].value;
        else if (str_eq(params[i].key, "description")) *out_description = params[i].value;
        else if (str_eq(params[i].key, "status")) *out_status = params[i].value;
        else if (str_eq(params[i].key, "priority")) *out_priority = params[i].value;
        else if (str_eq(params[i].key, "due_at")) *out_due_at = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) *out_csrf = params[i].value;
    }

    return CRM_OK;
}

/*
 * Helper: Validate and parse project update form data
 * NASA Rule 4: < 60 lines
 */
static CrmError validate_and_parse_project_update(const HttpRequest *req, HttpResponse *resp,
                                                   WorkCtx *ctx, int64_t *out_id,
                                                   const char **out_name, const char **out_description,
                                                   const char **out_status, const char **out_priority,
                                                   const char **out_due_at)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(out_id != NULL);

    if (parse_project_id(req->path, out_id) != CRM_OK) {
        return CRM_ERR_INVALID_ARG;
    }

    FormParam params[8];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena, params, 8, &param_count));
    }

    const char *csrf;
    CRM_CHECK(parse_project_update_form(params, param_count, out_name, out_description,
                                        out_status, out_priority, out_due_at, &csrf));

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for project update");
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Handler: Update existing project
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_update(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    const char *name, *description, *status, *priority, *due_at;
    CrmError err = validate_and_parse_project_update(req, resp, ctx, &id, &name,
                                                      &description, &status, &priority, &due_at);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid request", req);
    }

    if (!name) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Name required", req);
    }

    CrmError validate_err = validate_project_form(name, description);
    if (validate_err == CRM_ERR_OVERFLOW) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Input too long", req);
    }
    if (validate_err != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid input", req);
    }

    DB_ACQUIRE(ctx, db);
    err = execute_project_update(db, id, name, description, status, priority, due_at);
    DB_RELEASE(ctx, db);

    if (err == CRM_ERR_NOT_FOUND) return http_response_not_found(resp, req);
    if (err != CRM_OK) return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Update failed", req);

    log_info("Updated project id=%ld", (long)id);

    char redirect_buf[64];
    int n = snprintf(redirect_buf, sizeof(redirect_buf), "/work/%ld", (long)id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(redirect_buf));

    return send_redirect_response(req, resp, redirect_buf);
}

/*
 * Helper: Validate CSRF token from form parameters
 * NASA Rule 4: < 60 lines
 */
static CrmError validate_csrf_from_params(FormParam *params, size_t param_count,
                                          void *session_store, const char *session_id,
                                          const char **out_csrf)
{
    CRM_ASSERT(params != NULL);
    CRM_ASSERT(session_store != NULL);
    CRM_ASSERT(out_csrf != NULL);
    CRM_ASSERT(param_count <= 8);  /* NASA Rule 2: Explicit loop bound check */

    /* Extract CSRF token from parameters */
    *out_csrf = NULL;
    /* NASA Rule 2: Fixed loop bound with explicit maximum */
    for (size_t i = 0; i < param_count && i < 8; i++) {
        if (str_eq(params[i].key, "_csrf")) {
            *out_csrf = params[i].value;
            break;
        }
    }

    /* Validate CSRF token */
    if (!html_validate_csrf_token_for_session(session_store, session_id, *out_csrf)) {
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/* Helper: Execute project archive in database */
static CrmError execute_project_archive(Database *db, int64_t id)
{
    char *query = sqlite3_mprintf(
        "UPDATE projects SET status='archived', updated_at=strftime('%%s','now') WHERE id=%lld",
        (sqlite3_int64)id);

    if (query == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    CrmError err = db_exec(db, query);
    int changes = db_changes(db);
    sqlite3_free(query);

    if (err != CRM_OK) return err;
    return (changes == 0) ? CRM_ERR_NOT_FOUND : CRM_OK;
}

/*
 * Handler: Archive a project (soft delete)
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_archive(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;  /* Already redirected to login */
    }

    /* Extract ID from path: /work/:id */
    const char *path = req->path;
    if (strncmp(path, "/work/", 6) != 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    int64_t id;
    if (str_parse_int64(path + 6, &id) != CRM_OK || id <= 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid project ID", req);
    }

    /* Parse body for CSRF token */
    FormParam params[4];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena, params, 4, &param_count));
    }

    /* Validate CSRF token */
    const char *csrf = NULL;
    CrmError err = validate_csrf_from_params(params, param_count, ctx->session_store,
                                    req->session_id, &csrf);
    if (err != CRM_OK) {
        log_warn("CSRF validation failed for project archive");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);
    err = execute_project_archive(db, id);
    DB_RELEASE(ctx, db);

    if (err == CRM_ERR_NOT_FOUND) return http_response_not_found(resp, req);
    if (err != CRM_OK) return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to archive", req);

    log_info("Archived project id=%ld", (long)id);

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/work"));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }
    return http_response_redirect(resp, "/work");
}

static CrmError execute_project_delete(Database *db, int64_t id)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(id > 0);

    CrmError err = db_project_delete(db, id);
    int changes = db_changes(db);

    if (err != CRM_OK) return err;
    return (changes == 0) ? CRM_ERR_NOT_FOUND : CRM_OK;
}

CrmError handler_work_delete(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    const char *path = req->path;
    if (strncmp(path, "/work/", 6) != 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    int64_t id;
    if (str_parse_int64(path + 6, &id) != CRM_OK || id <= 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid project ID", req);
    }

    FormParam params[4];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena, params, 4, &param_count));
    }

    const char *csrf = NULL;
    CrmError err = validate_csrf_from_params(params, param_count, ctx->session_store,
                                    req->session_id, &csrf);
    if (err != CRM_OK) {
        log_warn("CSRF validation failed for project delete");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    DB_ACQUIRE(ctx, db);
    err = execute_project_delete(db, id);
    DB_RELEASE(ctx, db);

    if (err == CRM_ERR_NOT_FOUND) return http_response_not_found(resp, req);
    if (err != CRM_OK) return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to delete", req);

    log_info("Deleted project id=%ld", (long)id);

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/work"));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }
    return http_response_redirect(resp, "/work");
}

/* Helper: Render new task HTML fragment */
static CrmError render_new_task_html(HtmlBuilder *hb, int64_t task_id, const char *title)
{
    CRM_ASSERT(hb != NULL);  /* NASA Rule 5: precondition */
    CRM_ASSERT(task_id > 0);  /* NASA Rule 5: second assertion */

    const char *csrf_json = html_get_csrf_json(hb);
    CRM_ASSERT(csrf_json != NULL);  /* NASA Rule 7: NULL check before use */
    CRM_CHECK(html_writef(hb,
        "    <div class=\"list-item\">\n"
        "      <label>\n"
        "        <input type=\"checkbox\" hx-post=\"/work/tasks/%l/toggle\" "
        "hx-vals='%r' hx-target=\"closest .list-item\" hx-swap=\"outerHTML\">\n"
        "        <span>%s</span>\n"
        "      </label>\n",
        task_id, csrf_json, title));

    /* Edit and Delete buttons */
    CRM_CHECK(html_write_raw(hb, "      <div class=\"flex gap-1\">\n"));

    char edit_url[64];
    int n = snprintf(edit_url, sizeof(edit_url), "/work/tasks/%ld/edit", (long)task_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(edit_url));
    CRM_CHECK(html_writef(hb,
        "        <button class=\"btn btn-sm btn-secondary\" hx-get=\"%s\" "
        "hx-target=\"#main-content\">Edit</button>\n",
        edit_url));

    CRM_CHECK(html_write_raw(hb, "        "));
    char task_url[64];
    n = snprintf(task_url, sizeof(task_url), "/work/tasks/%ld", (long)task_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(task_url));  /* NASA Rule 7: Check snprintf return */
    CRM_CHECK(html_delete_button_with_fallback(hb, task_url, "Delete",
                                                 "btn btn-sm btn-danger",
                                                 "closest .list-item", "outerHTML",
                                                 "Delete this task?"));

    CRM_CHECK(html_write_raw(hb, "      </div>\n"));
    CRM_CHECK(html_write_raw(hb, "    </div>\n"));
    return CRM_OK;
}

/* Helper: Parse project ID from /work/:id/tasks path */
static CrmError parse_project_id_for_task(const char *path, int64_t *out_id)
{
    CRM_ASSERT(path != NULL);  /* NASA Rule 5: precondition */
    CRM_ASSERT(out_id != NULL);  /* NASA Rule 5: second assertion */

    if (strncmp(path, "/work/", 6) != 0) {
        return CRM_ERR_INVALID_ARG;
    }

    const char *id_str = path + 6;
    const char *tasks_part = strstr(id_str, "/tasks");
    if (!tasks_part) {
        return CRM_ERR_INVALID_ARG;
    }

    if (str_parse_int64(id_str, out_id) != CRM_OK || *out_id <= 0) {
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Helper: Parse and validate task add form
 * NASA Rule 4: < 60 lines
 */
static CrmError parse_and_validate_task_add(const HttpRequest *req, HttpResponse *resp,
                                              WorkCtx *ctx, const char **out_title)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(out_title != NULL);

    FormParam params[8];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena, params, 8, &param_count));
    }

    const char *csrf = NULL;
    *out_title = NULL;
    for (size_t i = 0; i < param_count && i < 8; i++) {
        if (str_eq(params[i].key, "title")) *out_title = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) csrf = params[i].value;
    }

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for task add");
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Handler: Add a task to a project
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_add_task(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t project_id;
    if (parse_project_id_for_task(req->path, &project_id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    const char *title;
    CrmError err = parse_and_validate_task_add(req, resp, ctx, &title);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    if (!title || !*title) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Task title required", req);
    }

    if (strlen(title) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Title too long (max 255 chars)", req);
    }

    DB_ACQUIRE(ctx, db);
    int64_t task_id;
    err = db_task_insert(db, project_id, title, &task_id);
    DB_RELEASE(ctx, db);

    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to add task", req);
    }

    log_info("Added task to project %ld: %s (id=%ld)", (long)project_id, title, (long)task_id);

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));
    CRM_CHECK(render_new_task_html(&hb, task_id, title));
    return html_send_fragment(resp, &hb);
}

/*
 * Helper: Parse task ID from URL path
 * NASA Rule 4: < 60 lines
 */
static CrmError parse_task_id_from_path(const char *path, int64_t *out_task_id)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(out_task_id != NULL);

    /* Validate path prefix: /work/tasks/:id/toggle */
    if (strncmp(path, "/work/tasks/", 12) != 0) {
        return CRM_ERR_INVALID_ARG;
    }

    /* Extract ID portion after /work/tasks/ */
    const char *id_str = path + 12;

    /* Parse and validate task ID */
    if (str_parse_int64(id_str, out_task_id) != CRM_OK || *out_task_id <= 0) {
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Helper: Fetch task data from database
 * NASA Rule 4: < 60 lines
 */
static CrmError fetch_task_data_db(Database *db, int64_t task_id, TaskViewData *out_data)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(task_id > 0);
    CRM_ASSERT(out_data != NULL);

    /* Build query using safe SQL construction */
    char *query = sqlite3_mprintf(
        "SELECT id, title, description, done, due_at FROM tasks WHERE id = %lld",
        (sqlite3_int64)task_id);

    if (query == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    /* Initialize output data */
    out_data->task_id = 0;
    out_data->title[0] = '\0';
    out_data->description[0] = '\0';
    out_data->due_at[0] = '\0';
    out_data->done = 0;
    out_data->found = 0;

    /* Execute query */
    CrmError err = db_query(db, query, task_view_callback, out_data);
    sqlite3_free(query);
    CRM_CHECK(err);

    /* Verify task was found */
    if (!out_data->found) {
        return CRM_ERR_NOT_FOUND;
    }

    return CRM_OK;
}

/*
 * Helper: Toggle task status in database
 * NASA Rule 4: < 60 lines
 */
static CrmError toggle_task_status_db(Database *db, int64_t task_id,
                                      int current_done, int *out_new_done)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(task_id > 0);
    CRM_ASSERT(out_new_done != NULL);

    /* Toggle the done state */
    *out_new_done = !current_done;

    /* Update in database */
    CrmError err = db_task_set_done(db, task_id, *out_new_done);
    CRM_CHECK(err);

    log_info("Toggled task id=%ld to done=%d", (long)task_id, *out_new_done);

    return CRM_OK;
}

/*
 * Helper: Render updated task HTML fragment
 * NASA Rule 4: < 60 lines
 */
static CrmError render_task_html(HtmlBuilder *hb, const TaskViewData *task_data,
                                 int64_t task_id, int new_done)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(task_data != NULL);
    CRM_ASSERT(task_id > 0);

    /* Start list item container */
    CRM_CHECK(html_write_raw(hb, "    <div class=\"list-item\">\n      <label>\n"));

    /* Render checkbox and task title */
    const char *csrf_json = html_get_csrf_json(hb);
    CRM_CHECK(html_writef(hb,
        "        <input type=\"checkbox\"%s hx-post=\"/work/tasks/%l/toggle\" "
        "hx-vals='%r' hx-target=\"closest .list-item\" hx-swap=\"outerHTML\">\n"
        "        <span%s>%s</span>\n",
        new_done ? " checked" : "", task_id, csrf_json,
        new_done ? " class=\"task-done\"" : "",
        task_data->title));

    /* Close label */
    CRM_CHECK(html_write_raw(hb, "      </label>\n"));

    /* Optional description */
    if (task_data->description[0]) {
        CRM_CHECK(html_writef(hb,
            "      <div class=\"text-sm text-muted\">%s</div>\n", task_data->description));
    }

    /* Delete button with form fallback */
    CRM_CHECK(html_write_raw(hb, "      "));
    char task_url[64];
    int n = snprintf(task_url, sizeof(task_url), "/work/tasks/%ld", (long)task_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(task_url));  /* NASA Rule 7: Check snprintf return */
    CRM_CHECK(html_delete_button_with_fallback(hb, task_url, "Delete",
                                                 "btn btn-sm btn-danger",
                                                 "closest .list-item", "outerHTML",
                                                 "Delete this task?"));

    CRM_CHECK(html_write_raw(hb, "    </div>\n"));

    return CRM_OK;
}

/*
 * Helper: Execute task toggle in database
 * NASA Rule 4: < 60 lines
 */
static CrmError execute_task_toggle(WorkCtx *ctx, int64_t task_id,
                                    TaskViewData *task_data, int *new_done)
{
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(task_data != NULL);
    CRM_ASSERT(new_done != NULL);
    CRM_ASSERT(task_id > 0);  /* NASA Rule 5: additional assertion */

    DB_ACQUIRE(ctx, db);

    CrmError err = fetch_task_data_db(db, task_id, task_data);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return err;
    }

    err = toggle_task_status_db(db, task_id, task_data->done, new_done);
    DB_RELEASE(ctx, db);

    return err;
}

/*
 * Handler: Toggle task completion status
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_toggle_task(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);  /* NASA Rule 5: second assertion */

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;  /* Already redirected to login */
    }

    /* Extract task ID from URL path */
    int64_t task_id;
    CrmError err = parse_task_id_from_path(req->path, &task_id);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid task ID", req);
    }

    /* Parse body and validate CSRF token */
    FormParam params[4];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena, params, 4, &param_count));
    }

    const char *csrf = NULL;
    err = validate_csrf_from_params(params, param_count, ctx->session_store, req->session_id, &csrf);
    if (err != CRM_OK) {
        log_warn("CSRF validation failed for task toggle");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    /* Execute toggle in database */
    TaskViewData task_data;
    int new_done;
    err = execute_task_toggle(ctx, task_id, &task_data, &new_done);
    if (err != CRM_OK) {
        return (err == CRM_ERR_NOT_FOUND) ? http_response_not_found(resp, req)
             : http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to toggle task", req);
    }

    /* Render updated task HTML */
    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));
    CRM_CHECK(render_task_html(&hb, &task_data, task_id, new_done));

    return html_send_fragment(resp, &hb);
}

/*
 * Helper: Execute task deletion in database
 * NASA Rule 4: < 60 lines
 */
static CrmError execute_task_deletion(Database *db, int64_t task_id)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(task_id > 0);

    /* Build delete query using safe SQL construction */
    char *query = sqlite3_mprintf("DELETE FROM tasks WHERE id = %lld", (sqlite3_int64)task_id);
    if (query == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    /* Execute deletion */
    CrmError err = db_exec(db, query);
    int changes = db_changes(db);
    sqlite3_free(query);

    if (err != CRM_OK) return err;
    return (changes == 0) ? CRM_ERR_NOT_FOUND : CRM_OK;
}

/*
 * Helper: Parse and validate CSRF for task deletion
 * NASA Rule 4: < 60 lines
 */
static CrmError parse_and_validate_task_delete(const HttpRequest *req, HttpResponse *resp,
                                                 WorkCtx *ctx)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(ctx != NULL);

    FormParam params[4];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena,
                                  params, 4, &param_count));
    }

    const char *csrf = NULL;
    CrmError err = validate_csrf_from_params(params, param_count, ctx->session_store,
                                             req->session_id, &csrf);
    if (err != CRM_OK) {
        log_warn("CSRF validation failed for task delete");
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Handler: Delete a task
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_delete_task(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t task_id;
    CrmError err = parse_task_id_from_path(req->path, &task_id);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid task ID", req);
    }

    err = parse_and_validate_task_delete(req, resp, ctx);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    DB_ACQUIRE(ctx, db);
    err = execute_task_deletion(db, task_id);
    DB_RELEASE(ctx, db);

    if (err == CRM_ERR_NOT_FOUND) {
        return http_response_not_found(resp, req);
    }
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to delete task", req);
    }

    log_info("Deleted task id=%ld", (long)task_id);

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/work"));
    }

    CRM_CHECK(http_response_set_status(resp, HTTP_204_NO_CONTENT));
    return CRM_OK;
}

/*
 * Helper: Execute task update in database
 * NASA Rule 4: < 60 lines
 */
static CrmError execute_task_update(Database *db, int64_t task_id, const char *title,
                                    const char *description, const char *priority, const char *due_at)
{
    CRM_ASSERT(db != NULL);
    CRM_ASSERT(task_id > 0);
    CRM_ASSERT(title != NULL);

    /* Build update query using safe SQL construction */
    int priority_val = priority ? atoi(priority) : 0;
    char *query = sqlite3_mprintf(
        "UPDATE tasks SET title=%Q, description=%Q, priority=%d, due_at=%Q WHERE id=%lld",
        title,
        (description && *description) ? description : NULL,
        priority_val,
        (due_at && *due_at) ? due_at : NULL,
        (sqlite3_int64)task_id);

    if (query == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    /* Execute update */
    CrmError err = db_exec(db, query);
    int changes = db_changes(db);
    sqlite3_free(query);

    if (err != CRM_OK) return err;
    return (changes == 0) ? CRM_ERR_NOT_FOUND : CRM_OK;
}

/*
 * Helper: Render task edit form
 * NASA Rule 4: < 60 lines
 */
static CrmError render_task_edit_form(HtmlBuilder *hb, int64_t task_id,
                                      const TaskViewData *task_data)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(task_id > 0);
    CRM_ASSERT(task_data != NULL);

    CRM_CHECK(html_writef(hb, "<h1>Edit Task</h1>\n"));
    CRM_CHECK(html_card_start(hb, NULL));

    char form_action[64];
    int n = snprintf(form_action, sizeof(form_action), "/work/tasks/%ld", (long)task_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(form_action));

    CRM_CHECK(html_form_start(hb, form_action, "PUT", NULL, NULL));
    CRM_CHECK(html_input(hb, "text", "title", "Task Title", task_data->title));
    CRM_CHECK(html_textarea(hb, "description", "Description",
        task_data->description[0] ? task_data->description : NULL));
    CRM_CHECK(html_input(hb, "number", "priority", "Priority (0-5)", "0"));
    CRM_CHECK(html_input(hb, "datetime-local", "due_at", "Due Date",
        task_data->due_at[0] ? task_data->due_at : NULL));

    CRM_CHECK(html_write_raw(hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(hb, "submit", "Save Changes", "btn-primary"));
    CRM_CHECK(html_write_raw(hb,
        "  <a href=\"/work\" class=\"btn btn-secondary\" "
        "hx-get=\"/work\" hx-target=\"#main-content\">Cancel</a>\n"));
    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    CRM_CHECK(html_form_end(hb));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

/*
 * Handler: Show edit task form
 * NASA Rule 4: < 60 lines
 */
CrmError handler_work_edit_task(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    /* Extract task ID from path: /work/tasks/:id/edit */
    int64_t task_id;
    CrmError err = parse_task_id_from_path(req->path, &task_id);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid task ID", req);
    }

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Fetch task data */
    TaskViewData task_data;
    err = fetch_task_data_db(db, task_id, &task_data);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return (err == CRM_ERR_NOT_FOUND) ? http_response_not_found(resp, req)
             : http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to fetch task", req);
    }

    /* Build HTML response */
    HtmlBuilder hb;
    err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_start(&hb, "Edit Task", "/work");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = render_task_edit_form(&hb, task_id, &task_data);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_end(&hb);
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

/*
 * Helper: Parse task form parameters
 * NASA Rule 4: < 60 lines
 */
static CrmError parse_task_form(FormParam *params, size_t param_count,
                                const char **out_title, const char **out_description,
                                const char **out_priority, const char **out_due_at,
                                const char **out_csrf)
{
    CRM_ASSERT(params != NULL);
    CRM_ASSERT(out_title != NULL);
    CRM_ASSERT(out_description != NULL);
    CRM_ASSERT(out_csrf != NULL);

    *out_title = NULL;
    *out_description = NULL;
    *out_priority = NULL;
    *out_due_at = NULL;
    *out_csrf = NULL;

    for (size_t i = 0; i < param_count && i < 8; i++) {
        if (str_eq(params[i].key, "title")) *out_title = params[i].value;
        else if (str_eq(params[i].key, "description")) *out_description = params[i].value;
        else if (str_eq(params[i].key, "priority")) *out_priority = params[i].value;
        else if (str_eq(params[i].key, "due_at")) *out_due_at = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) *out_csrf = params[i].value;
    }

    return CRM_OK;
}

/*
 * Helper: Validate task form data
 * NASA Rule 4: < 60 lines
 */
static CrmError validate_task_form(const char *title, const char *description)
{
    CRM_ASSERT(title != NULL);

    if (!*title) {
        return CRM_ERR_INVALID_ARG;
    }

    if (strlen(title) > 255) {
        return CRM_ERR_OVERFLOW;
    }

    if (description && strlen(description) > 4096) {
        return CRM_ERR_OVERFLOW;
    }

    return CRM_OK;
}

/*
 * Helper: Validate and parse task update form
 * NASA Rule 4: < 60 lines
 */
static CrmError validate_and_parse_task_update(const HttpRequest *req, HttpResponse *resp,
                                                 WorkCtx *ctx, const char **out_title,
                                                 const char **out_description,
                                                 const char **out_priority, const char **out_due_at)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(out_title != NULL);

    FormParam params[8];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena, params, 8, &param_count));
    }

    const char *csrf;
    CRM_CHECK(parse_task_form(params, param_count, out_title, out_description,
                              out_priority, out_due_at, &csrf));

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for task update");
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

/*
 * Handler: Update task
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_update_task(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t task_id;
    CrmError err = parse_task_id_from_path(req->path, &task_id);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid task ID", req);
    }

    const char *title, *description, *priority, *due_at;
    err = validate_and_parse_task_update(req, resp, ctx, &title, &description, &priority, &due_at);
    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    if (!title) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Task title required", req);
    }

    CrmError validate_err = validate_task_form(title, description);
    if (validate_err == CRM_ERR_OVERFLOW) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Input too long", req);
    }
    if (validate_err != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid input", req);
    }

    DB_ACQUIRE(ctx, db);
    err = execute_task_update(db, task_id, title, description, priority, due_at);
    DB_RELEASE(ctx, db);

    if (err == CRM_ERR_NOT_FOUND) return http_response_not_found(resp, req);
    if (err != CRM_OK) return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Update failed", req);

    log_info("Updated task id=%ld", (long)task_id);
    return send_redirect_response(req, resp, "/work");
}

/*
 * Helper: Render today's tasks content
 * NASA Rule 4: < 60 lines
 */
static CrmError render_today_tasks_content(HtmlBuilder *hb, Database *db)
{
    CRM_ASSERT(hb != NULL);
    CRM_ASSERT(db != NULL);

    CRM_CHECK(html_write_raw(hb,
        "<h1>Today's Tasks</h1>\n"
        "<div class=\"card\">\n"));

    TaskListCtx task_ctx = { .hb = hb, .count = 0 };
    const char *task_sql =
        "SELECT t.id, t.title, t.done, p.name "
        "FROM tasks t "
        "LEFT JOIN projects p ON t.project_id = p.id "
        "WHERE t.done = 0 AND (t.due_at <= strftime('%s', 'now', 'start of day', '+1 day') "
        "OR t.due_at IS NULL) "
        "ORDER BY t.priority DESC, t.created_at ASC LIMIT 100";

    CrmError err = db_query(db, task_sql, task_list_callback, &task_ctx);

    if (err != CRM_OK || task_ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No tasks for today", "/work", "View Projects"));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    return CRM_OK;
}

/*
 * Handler: Show today's tasks page
 * NASA Rule 4: < 60 lines (refactored with helper functions)
 */
CrmError handler_work_today(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    WorkCtx *ctx = (WorkCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return err;
    }

    if (!req->is_htmx) {
        err = html_layout_start(&hb, "Today's Tasks", "/work");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = render_today_tasks_content(&hb, db);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_end(&hb);
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

CrmError work_register_routes(HttpServer *server, WorkCtx *ctx)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(ctx);
    CRM_ASSERT(ctx->db != NULL);  /* NASA Rule 5: db must be initialized before routes */

    HttpRoute routes[] = {
        { HTTP_GET, "/work", handler_work_list, ctx },
        { HTTP_POST, "/work", handler_work_create, ctx },
        { HTTP_GET, "/work/new", handler_work_new, ctx },
        { HTTP_GET, "/work/today", handler_work_today, ctx },
        { HTTP_POST, "/work/:id/tasks", handler_work_add_task, ctx },
        { HTTP_GET, "/work/tasks/:id/edit", handler_work_edit_task, ctx },
        { HTTP_PUT, "/work/tasks/:id", handler_work_update_task, ctx },
        { HTTP_POST, "/work/tasks/:id/toggle", handler_work_toggle_task, ctx },
        { HTTP_DELETE, "/work/tasks/:id", handler_work_delete_task, ctx },
        { HTTP_GET, "/work/:id/edit", handler_work_edit, ctx },
        { HTTP_GET, "/work/:id", handler_work_view, ctx },
        { HTTP_PUT, "/work/:id", handler_work_update, ctx },
        { HTTP_DELETE, "/work/:id/permanent", handler_work_delete, ctx },
        { HTTP_DELETE, "/work/:id", handler_work_archive, ctx },
    };

    /* NASA Rule 2: bounded loop */
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        CRM_CHECK(http_server_add_route(server, &routes[i]));
    }

    return CRM_OK;
}
