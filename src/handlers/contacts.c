#include "handlers/contacts.h"
#include "auth/middleware.h"
#include "render/html.h"
#include "http/parser.h"
#include "util/log.h"
#include "util/string.h"
#include "db/crypto.h"

#include <string.h>
#include <stdlib.h>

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

static CrmError render_contact_item(HtmlBuilder *hb, int64_t id,
                                    const char *name, const char *email)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(name);
    CRM_ASSERT(id > 0);

    CRM_CHECK(html_writef(hb,
        "<div class=\"list-item\" id=\"contact-%l\">\n"
        "  <div>\n"
        "    <strong>%s</strong>\n",
        id, name));

    if (email && *email) {
        CRM_CHECK(html_writef(hb, "    <div class=\"text-sm text-muted\">%s</div>\n", email));
    }

    CRM_CHECK(html_writef(hb,
        "  </div>\n"
        "  <div class=\"flex gap-sm\">\n"
        "    <a href=\"/contacts/%l\" class=\"btn btn-sm btn-secondary\" "
        "hx-get=\"/contacts/%l\" hx-target=\"#main-content\" aria-label=\"View contact\">View</a>\n"
        "    ",
        id, id));

    char action_url[64];
    int n = snprintf(action_url, sizeof(action_url), "/contacts/%ld", (long)id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(action_url));

    char target_id[64];
    n = snprintf(target_id, sizeof(target_id), "#contact-%ld", (long)id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(target_id));

    CRM_CHECK(html_delete_button_with_fallback(hb, action_url, "Delete",
                                                 "btn btn-sm btn-danger",
                                                 target_id, "outerHTML",
                                                 "Are you sure you want to delete this contact?"));

    CRM_CHECK(html_write_raw(hb,
        "  </div>\n"
        "</div>\n"));

    return CRM_OK;
}

typedef struct {
    HtmlBuilder *hb;
    int count;
} ListCtx;

static CrmError list_callback(void *user_data, int col_count,
                              const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    ListCtx *ctx = (ListCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->hb != NULL);
    CRM_ASSERT(col_count >= 3);
    CRM_ASSERT(col_values != NULL);

    int64_t id = col_values[0] ? atoll(col_values[0]) : 0;
    const char *name = col_values[1] ? col_values[1] : "";
    const char *email = col_values[2];

    char email_decrypted[512];
    const char *email_to_render = email;

    if (db_crypto_is_enabled() && email && *email) {
        size_t decrypted_len;
        CrmError decrypt_err = db_decrypt_field(email, strlen(email),
                                                email_decrypted, sizeof(email_decrypted),
                                                &decrypted_len);
        if (decrypt_err == CRM_OK) {
            email_to_render = email_decrypted;
        } else {
            log_warn("Failed to decrypt email for contact id=%ld, may be plaintext", (long)id);
        }
    }

    CRM_CHECK(render_contact_item(ctx->hb, id, name, email_to_render));
    ctx->count++;

    return CRM_OK;
}

static CrmError render_contacts_list_html(HtmlBuilder *hb, Database *db)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);
    CRM_ASSERT(hb->arena != NULL);

    CRM_CHECK(html_write_raw(hb,
        "<div class=\"flex justify-between items-center mb-2\">\n"
        "  <h1>Contacts</h1>\n"
        "  <a href=\"/contacts/new\" class=\"btn btn-primary\" "
        "hx-get=\"/contacts/new\" hx-target=\"#main-content\">Add Contact</a>\n"
        "</div>\n"));

    CRM_CHECK(html_card_start(hb, NULL));
    CRM_CHECK(html_write_raw(hb, "<div id=\"contact-list\">\n"));

    ListCtx list_ctx = { .hb = hb, .count = 0 };
    const char *sql = "SELECT id, name, email FROM contacts ORDER BY name LIMIT 100";
    CrmError err = db_query(db, sql, list_callback, &list_ctx);

    if (err != CRM_OK || list_ctx.count == 0) {
        CRM_CHECK(html_empty_state(hb, "No contacts yet", "/contacts/new", "Add your first contact"));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

CrmError handler_contacts_list(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    ContactsCtx *ctx = (ContactsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError init_err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (init_err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return init_err;
    }

    if (!req->is_htmx) {
        CrmError err = html_layout_start(&hb, "Contacts", "/contacts");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    CrmError err = render_contacts_list_html(&hb, db);
    if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }

    if (!req->is_htmx) {
        err = html_layout_end(&hb);
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

CrmError handler_contacts_new(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    ContactsCtx *ctx = (ContactsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;  /* Already redirected to login */
    }

    HtmlBuilder hb;
    CRM_CHECK(html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(&hb, "New Contact", "/contacts"));
    }

    CRM_CHECK(html_write_raw(&hb, "<h1>New Contact</h1>\n"));

    CRM_CHECK(html_card_start(&hb, NULL));
    CRM_CHECK(html_form_start(&hb, "/contacts", "POST", "#main-content", "innerHTML"));

    CRM_CHECK(html_input(&hb, "text", "name", "Name", NULL));
    CRM_CHECK(html_input(&hb, "email", "email", "Email", NULL));
    CRM_CHECK(html_input(&hb, "tel", "phone", "Phone", NULL));
    CRM_CHECK(html_input(&hb, "text", "company", "Company", NULL));
    CRM_CHECK(html_input(&hb, "text", "role", "Role", NULL));
    CRM_CHECK(html_textarea(&hb, "notes", "Notes", NULL));

    CRM_CHECK(html_write_raw(&hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(&hb, "submit", "Create Contact", "btn-primary"));
    CRM_CHECK(html_write_raw(&hb,
        "  <a href=\"/contacts\" class=\"btn btn-secondary\" "
        "hx-get=\"/contacts\" hx-target=\"#main-content\">Cancel</a>\n"));
    CRM_CHECK(html_write_raw(&hb, "</div>\n"));

    CRM_CHECK(html_form_end(&hb));
    CRM_CHECK(html_card_end(&hb));

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_end(&hb));
    }

    CRM_CHECK(html_send(resp, &hb));
    return CRM_OK;
}

typedef struct {
    const char *name;
    const char *email;
    const char *phone;
    const char *company;
    const char *role;
    const char *notes;
    const char *csrf;
} ContactFormData;

static CrmError parse_contact_form(const HttpRequest *req, HttpResponse *resp,
                                   ContactFormData *form_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(form_data);
    CRM_ASSERT(resp->arena != NULL);

    /* Initialize form data */
    form_data->name = NULL;
    form_data->email = NULL;
    form_data->phone = NULL;
    form_data->company = NULL;
    form_data->role = NULL;
    form_data->notes = NULL;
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
    for (size_t i = 0; i < param_count; i++) {
        if (str_eq(params[i].key, "name")) form_data->name = params[i].value;
        else if (str_eq(params[i].key, "email")) form_data->email = params[i].value;
        else if (str_eq(params[i].key, "phone")) form_data->phone = params[i].value;
        else if (str_eq(params[i].key, "company")) form_data->company = params[i].value;
        else if (str_eq(params[i].key, "role")) form_data->role = params[i].value;
        else if (str_eq(params[i].key, "notes")) form_data->notes = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) form_data->csrf = params[i].value;
    }

    return CRM_OK;
}

static CrmError validate_contact_form_fields(const ContactFormData *form_data,
                                              HttpResponse *resp,
                                              const HttpRequest *req)
{
    CRM_CHECK_NULL(form_data);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(req);

    if (!form_data->name || !*form_data->name) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Name is required", req);
    }

    if (strlen(form_data->name) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Name too long (max 255 chars)", req);
    }
    if (form_data->email && strlen(form_data->email) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Email too long (max 255 chars)", req);
    }
    if (form_data->phone && strlen(form_data->phone) > 50) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Phone too long (max 50 chars)", req);
    }
    if (form_data->company && strlen(form_data->company) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Company too long (max 255 chars)", req);
    }
    if (form_data->role && strlen(form_data->role) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Role too long (max 255 chars)", req);
    }
    if (form_data->notes && strlen(form_data->notes) > 4000) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Notes too long (max 4000 chars)", req);
    }

    return CRM_OK;
}

static CrmError render_contact_create_response(const HttpRequest *req, HttpResponse *resp,
                                                int64_t id)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_ASSERT(id > 0);
    CRM_ASSERT(resp->arena != NULL);

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/contacts"));
        CRM_CHECK(http_response_set_status(resp, HTTP_201_CREATED));
        return CRM_OK;
    }

    return http_response_redirect(resp, "/contacts");
}

static CrmError validate_create_csrf(ContactsCtx *ctx, const HttpRequest *req,
                                      HttpResponse *resp, const char *csrf)
{
    CRM_CHECK_NULL(ctx);
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for contact create");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    return CRM_OK;
}

static CrmError insert_contact_db(ContactsCtx *ctx, const ContactFormData *form_data,
                                   const HttpRequest *req, HttpResponse *resp, int64_t *id)
{
    CRM_CHECK_NULL(ctx);
    CRM_CHECK_NULL(form_data);
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(id);

    DB_ACQUIRE(ctx, db);

    CrmError err = db_contact_insert(db, form_data->name, form_data->email, form_data->phone,
                                      form_data->company, form_data->role, form_data->notes, id);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to create contact", req);
    }

    DB_RELEASE(ctx, db);
    log_info("Created contact id=%ld", (long)*id);
    return CRM_OK;
}

CrmError handler_contacts_create(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    ContactsCtx *ctx = (ContactsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    ContactFormData form_data;
    CRM_CHECK(parse_contact_form(req, resp, &form_data));
    CRM_CHECK(validate_create_csrf(ctx, req, resp, form_data.csrf));
    CRM_CHECK(validate_contact_form_fields(&form_data, resp, req));

    int64_t id;
    CRM_CHECK(insert_contact_db(ctx, &form_data, req, resp, &id));

    return render_contact_create_response(req, resp, id);
}

static CrmError parse_contact_id_from_path(const char *path, int64_t *id)
{
    CRM_CHECK_NULL(path);
    CRM_CHECK_NULL(id);
    CRM_ASSERT(*path != '\0');

    if (strncmp(path, "/contacts/", 10) != 0) {
        return CRM_ERR_INVALID_ARG;
    }

    if (str_parse_int64(path + 10, id) != CRM_OK || *id <= 0) {
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

static CrmError parse_csrf_from_delete_body(const HttpRequest *req, HttpResponse *resp,
                                             const char **csrf)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(csrf);
    CRM_ASSERT(resp->arena != NULL);

    *csrf = NULL;

    FormParam params[4];
    size_t param_count = 0;
    if (req->body && req->body_len > 0) {
        CRM_CHECK(http_parse_form(req->body, req->body_len, resp->arena,
                                  params, 4, &param_count));
    }

    for (size_t i = 0; i < param_count; i++) {
        if (str_eq(params[i].key, "_csrf")) {
            *csrf = params[i].value;
            break;
        }
    }

    return CRM_OK;
}

static CrmError validate_delete_csrf(ContactsCtx *ctx, const HttpRequest *req,
                                      HttpResponse *resp, const char *csrf)
{
    CRM_CHECK_NULL(ctx);
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!html_validate_csrf_token_for_session(ctx->session_store, req->session_id, csrf)) {
        log_warn("CSRF validation failed for contact delete");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    return CRM_OK;
}

static CrmError execute_contact_deletion(ContactsCtx *ctx, int64_t id,
                                          const HttpRequest *req, HttpResponse *resp)
{
    CRM_CHECK_NULL(ctx);
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_ASSERT(id > 0);

    DB_ACQUIRE(ctx, db);
    CrmError err = db_contact_delete(db, id);
    DB_RELEASE(ctx, db);

    if (err != CRM_OK) {
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to delete", req);
    }

    log_info("Deleted contact id=%ld", (long)id);
    return CRM_OK;
}

static CrmError render_delete_response(const HttpRequest *req, HttpResponse *resp)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_ASSERT(resp->arena != NULL);

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", "/contacts"));
    }

    CRM_CHECK(http_response_set_status(resp, HTTP_204_NO_CONTENT));
    return CRM_OK;
}

CrmError handler_contacts_delete(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    ContactsCtx *ctx = (ContactsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    if (parse_contact_id_from_path(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    const char *csrf = NULL;
    CRM_CHECK(parse_csrf_from_delete_body(req, resp, &csrf));
    CRM_CHECK(validate_delete_csrf(ctx, req, resp, csrf));
    CRM_CHECK(execute_contact_deletion(ctx, id, req, resp));

    return render_delete_response(req, resp);
}

/* Query callback for contact view */
typedef struct {
    HtmlBuilder *hb;
    int found;
    int64_t contact_id;
} ViewContactCtx;

/* Helper: Render contact detail fields */
static CrmError render_contact_details(HtmlBuilder *hb,
                                        const char *email, const char *phone,
                                        const char *company, const char *role,
                                        const char *notes,
                                        const char *created_at, const char *updated_at)
{
    CRM_CHECK_NULL(hb);
    CRM_ASSERT(created_at != NULL);
    CRM_ASSERT(updated_at != NULL);

    CRM_CHECK(html_write_raw(hb, "<dl class=\"contact-details\">\n"));

    if (email && *email) {
        CRM_CHECK(html_writef(hb,
            "  <dt>Email</dt><dd><a href=\"mailto:%r\">%s</a></dd>\n",
            email, email));
    }

    if (phone && *phone) {
        CRM_CHECK(html_writef(hb,
            "  <dt>Phone</dt><dd><a href=\"tel:%r\">%s</a></dd>\n",
            phone, phone));
    }

    if (company && *company) {
        CRM_CHECK(html_writef(hb, "  <dt>Company</dt><dd>%s</dd>\n", company));
    }

    if (role && *role) {
        CRM_CHECK(html_writef(hb, "  <dt>Role</dt><dd>%s</dd>\n", role));
    }

    if (notes && *notes) {
        CRM_CHECK(html_writef(hb, "  <dt>Notes</dt><dd>%s</dd>\n", notes));
    }

    CRM_CHECK(html_writef(hb, "  <dt>Created</dt><dd>%s</dd>\n", created_at));
    CRM_CHECK(html_writef(hb, "  <dt>Updated</dt><dd>%s</dd>\n", updated_at));
    CRM_CHECK(html_write_raw(hb, "</dl>\n"));

    return CRM_OK;
}

/* Helper: Render contact action buttons */
static CrmError render_contact_actions(HtmlBuilder *hb, const char *id)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(id);
    CRM_ASSERT(*id != '\0');

    CRM_CHECK(html_write_raw(hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_writef(hb,
        "  <a href=\"/contacts/%s/edit\" class=\"btn btn-primary\" "
        "hx-get=\"/contacts/%s/edit\" hx-target=\"#main-content\">Edit</a>\n"
        "  ",
        id, id));

    /* Delete button with form fallback */
    char action_url[64];
    int n = snprintf(action_url, sizeof(action_url), "/contacts/%s", id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(action_url));  /* Check for truncation */

    CRM_CHECK(html_delete_button_with_fallback(hb, action_url, "Delete",
                                                 "btn btn-danger", "#main-content", NULL,
                                                 "Are you sure you want to delete this contact?"));

    CRM_CHECK(html_write_raw(hb, "</div>\n"));

    return CRM_OK;
}

static CrmError view_contact_callback(void *user_data, int col_count,
                                      const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    ViewContactCtx *ctx = (ViewContactCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->hb != NULL);
    CRM_ASSERT(col_count >= 9);
    CRM_ASSERT(col_values != NULL);

    ctx->found = 1;

    const char *id = col_values[0] ? col_values[0] : "0";
    const char *name = col_values[1] ? col_values[1] : "";
    const char *email = col_values[2] ? col_values[2] : "";
    const char *phone = col_values[3] ? col_values[3] : "";
    const char *company = col_values[4] ? col_values[4] : "";
    const char *role = col_values[5] ? col_values[5] : "";
    const char *notes = col_values[6] ? col_values[6] : "";
    const char *created_at = col_values[7] ? col_values[7] : "";
    const char *updated_at = col_values[8] ? col_values[8] : "";

    CRM_CHECK(html_writef(ctx->hb, "<h1>%s</h1>\n", name));
    CRM_CHECK(html_card_start(ctx->hb, NULL));

    CRM_CHECK(render_contact_details(ctx->hb, email, phone, company, role,
                                      notes, created_at, updated_at));

    CRM_CHECK(render_contact_actions(ctx->hb, id));
    CRM_CHECK(html_card_end(ctx->hb));

    return CRM_OK;
}

/* Query callback for interactions */
typedef struct {
    HtmlBuilder *hb;
    int count;
} InteractionCtx;

static CrmError interaction_callback(void *user_data, int col_count,
                                     const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    InteractionCtx *ctx = (InteractionCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->hb != NULL);
    CRM_ASSERT(col_count >= 5);
    CRM_ASSERT(col_values != NULL);

    const char *type = col_values[1] ? col_values[1] : "";
    const char *subject = col_values[2] ? col_values[2] : "";
    const char *content = col_values[3] ? col_values[3] : "";
    const char *occurred_at = col_values[4] ? col_values[4] : "";

    CRM_CHECK(html_write_raw(ctx->hb, "<div class=\"interaction-item\">\n"));
    CRM_CHECK(html_writef(ctx->hb,
        "  <div class=\"interaction-header\">\n"
        "    <span class=\"badge\">%s</span>\n"
        "    <span class=\"text-muted\">%s</span>\n"
        "  </div>\n",
        type, occurred_at));

    if (subject && *subject) {
        CRM_CHECK(html_writef(ctx->hb, "  <strong>%s</strong>\n", subject));
    }

    if (content && *content) {
        CRM_CHECK(html_writef(ctx->hb, "  <p>%s</p>\n", content));
    }

    CRM_CHECK(html_write_raw(ctx->hb, "</div>\n"));
    ctx->count++;

    return CRM_OK;
}

/* Helper: Render interactions section for contact view */
static CrmError render_interactions_section(HtmlBuilder *hb, Database *db, int64_t contact_id)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);
    CRM_ASSERT(contact_id > 0);

    /* Query interactions using prepared statements */
    CRM_CHECK(html_card_start(hb, "Interactions"));
    CRM_CHECK(html_write_raw(hb, "<div id=\"interactions-list\">\n"));

    InteractionCtx int_ctx = { .hb = hb, .count = 0 };
    CrmError err = db_interactions_by_contact(db, contact_id, 20, interaction_callback, &int_ctx);

    if (err == CRM_OK && int_ctx.count == 0) {
        CRM_CHECK(html_write_raw(hb, "<p class=\"text-muted\">No interactions yet.</p>\n"));
    }

    CRM_CHECK(html_write_raw(hb, "</div>\n"));
    CRM_CHECK(html_writef(hb,
        "<button class=\"btn btn-secondary\" "
        "hx-get=\"/contacts/%ld/interactions/new\" "
        "hx-target=\"#interaction-form\">Add Interaction</button>\n",
        contact_id));
    CRM_CHECK(html_write_raw(hb, "<div id=\"interaction-form\"></div>\n"));
    CRM_CHECK(html_card_end(hb));

    return CRM_OK;
}

static CrmError render_contact_view_content(HtmlBuilder *hb, Database *db,
                                             int64_t id, int *found)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(found);
    CRM_ASSERT(id > 0);

    ViewContactCtx view_ctx = { .hb = hb, .found = 0, .contact_id = id };
    CrmError err = db_contact_find_by_id(db, id, view_contact_callback, &view_ctx);

    if (err != CRM_OK || !view_ctx.found) {
        *found = 0;
        return err;
    }

    *found = 1;
    CRM_CHECK(render_interactions_section(hb, db, id));

    return CRM_OK;
}

static CrmError init_view_html_builder(HtmlBuilder *hb, HttpResponse *resp,
                                        SessionStore *session_store, const char *session_id)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(session_store);
    CRM_ASSERT(session_id != NULL);

    CrmError err = html_builder_init(hb, resp->arena, 0, session_store, session_id);
    if (err != CRM_OK) {
        return err;
    }

    return CRM_OK;
}

static CrmError render_view_with_layout(HtmlBuilder *hb, Database *db, int64_t id,
                                         const HttpRequest *req, int *found)
{
    CRM_CHECK_NULL(hb);
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(found);
    CRM_ASSERT(id > 0);

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_start(hb, "Contact Details", "/contacts"));
    }

    CrmError err = render_contact_view_content(hb, db, id, found);
    if (err != CRM_OK || !*found) {
        return err;
    }

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_end(hb));
    }

    return CRM_OK;
}

CrmError handler_contacts_view(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    ContactsCtx *ctx = (ContactsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    if (parse_contact_id_from_path(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError init_err = init_view_html_builder(&hb, resp, ctx->session_store, req->session_id);
    if (init_err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return init_err;
    }

    int found = 0;
    CrmError err = render_view_with_layout(&hb, db, id, req, &found);

    if (err != CRM_OK || !found) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_404_NOT_FOUND, "Contact not found", req);
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

/* Query callback for edit form */
typedef struct {
    HtmlBuilder *hb;
    int found;
    int64_t contact_id;
} EditContactCtx;

static CrmError edit_contact_callback(void *user_data, int col_count,
                                      const char **col_names, const char **col_values)
{
    (void)col_names;
    (void)col_count;
    EditContactCtx *ctx = (EditContactCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->hb != NULL);
    CRM_ASSERT(col_count >= 7);
    CRM_ASSERT(col_values != NULL);

    ctx->found = 1;

    const char *name = col_values[1] ? col_values[1] : "";
    const char *email = col_values[2] ? col_values[2] : "";
    const char *phone = col_values[3] ? col_values[3] : "";
    const char *company = col_values[4] ? col_values[4] : "";
    const char *role = col_values[5] ? col_values[5] : "";
    const char *notes = col_values[6] ? col_values[6] : "";

    /* Build edit form */
    char action_url[64];
    int n = snprintf(action_url, sizeof(action_url), "/contacts/%ld", (long)ctx->contact_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(action_url));  /* Check for truncation */

    CRM_CHECK(html_writef(ctx->hb, "<h1>Edit Contact</h1>\n"));
    CRM_CHECK(html_card_start(ctx->hb, NULL));
    CRM_CHECK(html_form_start(ctx->hb, action_url, "PUT", "#main-content", NULL));

    CRM_CHECK(html_input(ctx->hb, "text", "name", "Name", name));
    CRM_CHECK(html_input(ctx->hb, "email", "email", "Email", email));
    CRM_CHECK(html_input(ctx->hb, "tel", "phone", "Phone", phone));
    CRM_CHECK(html_input(ctx->hb, "text", "company", "Company", company));
    CRM_CHECK(html_input(ctx->hb, "text", "role", "Role", role));
    CRM_CHECK(html_textarea(ctx->hb, "notes", "Notes", notes));

    CRM_CHECK(html_write_raw(ctx->hb, "<div class=\"flex gap\">\n"));
    CRM_CHECK(html_button(ctx->hb, "submit", "Update Contact", "btn-primary"));

    char cancel_url[64];
    n = snprintf(cancel_url, sizeof(cancel_url), "/contacts/%ld", (long)ctx->contact_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(cancel_url));  /* Check for truncation */

    CRM_CHECK(html_writef(ctx->hb,
        "  <a href=\"%r\" class=\"btn btn-secondary\" "
        "hx-get=\"%r\" hx-target=\"#main-content\">Cancel</a>\n",
        cancel_url, cancel_url));
    CRM_CHECK(html_write_raw(ctx->hb, "</div>\n"));

    CRM_CHECK(html_form_end(ctx->hb));
    CRM_CHECK(html_card_end(ctx->hb));

    return CRM_OK;
}

/* Helper: Parse contact ID from edit path */
static CrmError parse_contact_edit_id(const char *path, int64_t *id)
{
    CRM_CHECK_NULL(path);
    CRM_CHECK_NULL(id);
    CRM_ASSERT(*path != '\0');

    if (strncmp(path, "/contacts/", 10) != 0) {
        return CRM_ERR_INVALID_ARG;
    }

    /* Find the ID part (before /edit) */
    const char *id_start = path + 10;
    const char *edit_part = strstr(id_start, "/edit");
    if (!edit_part) {
        return CRM_ERR_INVALID_ARG;
    }

    /* Create null-terminated copy of ID for parsing - NASA Rule 3: stack buffer */
    size_t id_len = (size_t)(edit_part - id_start);
    if (id_len == 0 || id_len > 20) {
        return CRM_ERR_INVALID_ARG;
    }

    char id_buf[21];
    memcpy(id_buf, id_start, id_len);
    id_buf[id_len] = '\0';

    /* Parse ID from null-terminated buffer */
    if (str_parse_int64(id_buf, id) != CRM_OK || *id <= 0) {
        return CRM_ERR_INVALID_ARG;
    }

    return CRM_OK;
}

CrmError handler_contacts_edit(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    ContactsCtx *ctx = (ContactsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;  /* Already redirected to login */
    }

    /* Extract ID from path: /contacts/:id/edit */
    int64_t id;
    if (parse_contact_edit_id(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    DB_ACQUIRE(ctx, db);

    HtmlBuilder hb;
    CrmError init_err = html_builder_init(&hb, resp->arena, 0, ctx->session_store, req->session_id);
    if (init_err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return init_err;
    }

    if (!req->is_htmx) {
        CrmError err = html_layout_start(&hb, "Edit Contact", "/contacts");
        if (err != CRM_OK) { DB_RELEASE(ctx, db); return err; }
    }

    /* Query contact details using prepared statements */
    EditContactCtx edit_ctx = { .hb = &hb, .found = 0, .contact_id = id };
    CrmError err = db_contact_find_by_id(db, id, edit_contact_callback, &edit_ctx);

    if (err != CRM_OK || !edit_ctx.found) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_404_NOT_FOUND, "Contact not found", req);
    }

    if (!req->is_htmx) {
        CRM_CHECK(html_layout_end(&hb));
    }

    err = html_send(resp, &hb);
    DB_RELEASE(ctx, db);
    return err;
}

/* Helper: Parse update form with extended fields */
typedef struct {
    const char *name;
    const char *email;
    const char *phone;
    const char *company;
    const char *role;
    const char *notes;
    const char *csrf;
} ContactUpdateFormData;

static CrmError parse_contact_update_form(const HttpRequest *req, HttpResponse *resp,
                                          ContactUpdateFormData *form_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(form_data);
    CRM_ASSERT(resp->arena != NULL);

    /* Initialize form data */
    form_data->name = NULL;
    form_data->email = NULL;
    form_data->phone = NULL;
    form_data->company = NULL;
    form_data->role = NULL;
    form_data->notes = NULL;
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
    for (size_t i = 0; i < param_count; i++) {
        if (str_eq(params[i].key, "name")) form_data->name = params[i].value;
        else if (str_eq(params[i].key, "email")) form_data->email = params[i].value;
        else if (str_eq(params[i].key, "phone")) form_data->phone = params[i].value;
        else if (str_eq(params[i].key, "company")) form_data->company = params[i].value;
        else if (str_eq(params[i].key, "role")) form_data->role = params[i].value;
        else if (str_eq(params[i].key, "notes")) form_data->notes = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) form_data->csrf = params[i].value;
    }

    return CRM_OK;
}

/* Helper: Validate update form and CSRF */
static CrmError validate_contact_update(const ContactUpdateFormData *form_data,
                                        HttpResponse *resp,
                                        SessionStore *session_store,
                                        const char *session_id,
                                        const HttpRequest *req)
{
    CRM_CHECK_NULL(form_data);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(session_store);
    CRM_ASSERT(session_id != NULL);

    /* Security: Validate CSRF token */
    if (!html_validate_csrf_token_for_session(session_store, session_id, form_data->csrf)) {
        log_warn("CSRF validation failed for contact update");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    if (!form_data->name || !*form_data->name) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Name is required", req);
    }

    /* Input length validation - NASA Rule 7: Check all inputs */
    if (strlen(form_data->name) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Name too long (max 255 chars)", req);
    }
    if (form_data->email && strlen(form_data->email) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Email too long (max 255 chars)", req);
    }
    if (form_data->phone && strlen(form_data->phone) > 50) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Phone too long (max 50 chars)", req);
    }
    if (form_data->company && strlen(form_data->company) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Company too long (max 255 chars)", req);
    }
    if (form_data->role && strlen(form_data->role) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Role too long (max 255 chars)", req);
    }
    if (form_data->notes && strlen(form_data->notes) > 4000) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Notes too long (max 4000 chars)", req);
    }

    return CRM_OK;
}

static CrmError render_contact_update_response(const HttpRequest *req, HttpResponse *resp,
                                                int64_t id)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_ASSERT(id > 0);
    CRM_ASSERT(resp->arena != NULL);

    char redirect_url[64];
    int n = snprintf(redirect_url, sizeof(redirect_url), "/contacts/%ld", (long)id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(redirect_url));

    if (req->is_htmx) {
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", redirect_url));
        CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));
        return CRM_OK;
    }

    return http_response_redirect(resp, redirect_url);
}

static CrmError update_contact_db(ContactsCtx *ctx, int64_t id,
                                   const ContactUpdateFormData *form_data,
                                   const HttpRequest *req, HttpResponse *resp)
{
    CRM_CHECK_NULL(ctx);
    CRM_CHECK_NULL(form_data);
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_ASSERT(id > 0);

    DB_ACQUIRE(ctx, db);

    CrmError err = db_contact_update(db, id, form_data->name, form_data->email, form_data->phone,
                                      form_data->company, form_data->role, form_data->notes);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to update contact", req);
    }

    DB_RELEASE(ctx, db);
    log_info("Updated contact id=%ld", (long)id);
    return CRM_OK;
}

CrmError handler_contacts_update(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    ContactsCtx *ctx = (ContactsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;
    }

    int64_t id;
    if (parse_contact_id_from_path(req->path, &id) != CRM_OK) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    ContactUpdateFormData form_data;
    CRM_CHECK(parse_contact_update_form(req, resp, &form_data));
    CRM_CHECK(validate_contact_update(&form_data, resp, ctx->session_store, req->session_id, req));
    CRM_CHECK(update_contact_db(ctx, id, &form_data, req, resp));

    return render_contact_update_response(req, resp, id);
}

/*
 * Helper: Parse interaction form fields from request
 * NASA Rule 4: Function under 60 lines
 */
typedef struct {
    const char *type;
    const char *subject;
    const char *content;
    const char *occurred_at_str;
    const char *csrf;
} InteractionFormData;

static CrmError parse_interaction_form(const HttpRequest *req, HttpResponse *resp,
                                       InteractionFormData *form_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(form_data);
    CRM_ASSERT(resp->arena != NULL);

    /* Initialize form data to NULL */
    form_data->type = NULL;
    form_data->subject = NULL;
    form_data->content = NULL;
    form_data->occurred_at_str = NULL;
    form_data->csrf = NULL;

    /* Parse form data - NASA Rule 2: bounded array */
    FormParam params[16];
    size_t param_count = 0;

    if (req->body && req->body_len > 0) {
        CrmError err = http_parse_form(req->body, req->body_len, resp->arena,
                                       params, 16, &param_count);
        if (err != CRM_OK) {
            return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid form data", req);
        }
    }

    /* Extract fields - NASA Rule 2: bounded loop */
    for (size_t i = 0; i < param_count && i < 16; i++) {
        if (str_eq(params[i].key, "type")) form_data->type = params[i].value;
        else if (str_eq(params[i].key, "subject")) form_data->subject = params[i].value;
        else if (str_eq(params[i].key, "content")) form_data->content = params[i].value;
        else if (str_eq(params[i].key, "occurred_at")) form_data->occurred_at_str = params[i].value;
        else if (str_eq(params[i].key, "_csrf")) form_data->csrf = params[i].value;
    }

    return CRM_OK;
}

/*
 * Helper: Validate interaction data and CSRF token
 * NASA Rule 4: Function under 60 lines
 */
static CrmError validate_interaction_data(const InteractionFormData *form_data,
                                          HttpResponse *resp,
                                          SessionStore *session_store,
                                          const char *session_id,
                                          const HttpRequest *req)
{
    CRM_CHECK_NULL(form_data);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(session_store);
    CRM_ASSERT(session_id != NULL);

    /* Security: Validate CSRF token */
    if (!html_validate_csrf_token_for_session(session_store, session_id, form_data->csrf)) {
        log_warn("CSRF validation failed for add interaction");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Invalid CSRF token", req);
    }

    /* Validate required fields */
    if (!form_data->type || !*form_data->type) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Type is required", req);
    }

    /* Validate type is one of allowed values - NASA Rule 2: bounded conditions */
    if (!str_eq(form_data->type, "call") &&
        !str_eq(form_data->type, "email") &&
        !str_eq(form_data->type, "meeting") &&
        !str_eq(form_data->type, "message") &&
        !str_eq(form_data->type, "note")) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid interaction type", req);
    }

    /* Input length validation - NASA Rule 7: Check all inputs */
    if (strlen(form_data->type) > 50) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Type too long (max 50 chars)", req);
    }
    if (form_data->subject && strlen(form_data->subject) > 255) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Subject too long (max 255 chars)", req);
    }
    if (form_data->content && strlen(form_data->content) > 4000) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Content too long (max 4000 chars)", req);
    }

    return CRM_OK;
}

/*
 * Helper: Insert interaction into database
 * NASA Rule 4: Function under 60 lines
 */
static CrmError insert_interaction_db(Database *db, int64_t contact_id,
                                      const InteractionFormData *form_data,
                                      int64_t *interaction_id)
{
    CRM_CHECK_NULL(db);
    CRM_CHECK_NULL(form_data);
    CRM_CHECK_NULL(interaction_id);
    CRM_ASSERT(contact_id > 0);

    /* Parse occurred_at timestamp if provided, otherwise use current time */
    int64_t occurred_at = 0;
    if (form_data->occurred_at_str && *form_data->occurred_at_str) {
        /* Simple timestamp parsing - in production use proper date parser */
        occurred_at = atoll(form_data->occurred_at_str);
    }

    /* Insert interaction using database helper with prepared statements */
    CrmError err = db_interaction_insert(db, contact_id, form_data->type,
                                          form_data->subject, form_data->content,
                                          occurred_at, interaction_id);
    if (err != CRM_OK) {
        return err;
    }

    CRM_ASSERT(*interaction_id > 0);
    return CRM_OK;
}

/*
 * Helper: Render interaction response (redirect or HTMX response)
 * NASA Rule 4: Function under 60 lines
 */
static CrmError render_interaction_response(const HttpRequest *req, HttpResponse *resp,
                                            int64_t contact_id, int64_t interaction_id)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_ASSERT(contact_id > 0);
    CRM_ASSERT(interaction_id > 0);
    CRM_ASSERT(resp->arena != NULL);

    log_info("Added interaction id=%ld for contact id=%ld",
             (long)interaction_id, (long)contact_id);

    /* Return success - redirect back to contact view - NASA Rule 2: bounded buffer */
    char redirect_url[64];
    int n = snprintf(redirect_url, sizeof(redirect_url), "/contacts/%ld", (long)contact_id);
    CRM_ASSERT(n > 0 && n < (int)sizeof(redirect_url));  /* Check for truncation */

    if (req->is_htmx) {
        /* For HTMX, use HX-Redirect header to reload contact page */
        CRM_CHECK(http_response_add_header(resp, "HX-Redirect", redirect_url));
        CRM_CHECK(http_response_set_status(resp, HTTP_201_CREATED));
        return CRM_OK;
    }

    /* Non-HTMX: standard redirect */
    return http_response_redirect(resp, redirect_url);
}

/*
 * POST /contacts/:id/interactions - Add interaction
 * NASA Rule 4: Function under 60 lines
 * Coordinates helper functions for parsing, validation, DB insert, and response
 */
CrmError handler_contacts_add_interaction(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    ContactsCtx *ctx = (ContactsCtx *)user_data;
    CRM_ASSERT(ctx != NULL);
    CRM_ASSERT(ctx->session_store != NULL);

    /* Require authentication */
    if (!auth_require(req, resp, ctx->session_store)) {
        return CRM_OK;  /* Already redirected to login */
    }

    /* Extract contact ID from path: /contacts/:id/interactions */
    const char *path = req->path;
    if (strncmp(path, "/contacts/", 10) != 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    /* Find the ID part (before /interactions) */
    const char *id_start = path + 10;
    const char *int_part = strstr(id_start, "/interactions");
    if (!int_part) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid path", req);
    }

    /* Parse contact ID */
    int64_t contact_id;
    if (str_parse_int64(id_start, &contact_id) != CRM_OK || contact_id <= 0) {
        return http_response_error(resp, HTTP_400_BAD_REQUEST, "Invalid contact ID", req);
    }

    /* Parse form fields */
    InteractionFormData form_data;
    CRM_CHECK(parse_interaction_form(req, resp, &form_data));

    /* Validate form data and CSRF token */
    CRM_CHECK(validate_interaction_data(&form_data, resp, ctx->session_store, req->session_id, req));

    /* Thread-safe DB access */
    DB_ACQUIRE(ctx, db);

    /* Insert interaction into database */
    int64_t interaction_id;
    CrmError err = insert_interaction_db(db, contact_id, &form_data, &interaction_id);
    if (err != CRM_OK) {
        DB_RELEASE(ctx, db);
        return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Failed to add interaction", req);
    }

    DB_RELEASE(ctx, db);

    /* Render response (redirect or HTMX) */
    return render_interaction_response(req, resp, contact_id, interaction_id);
}

CrmError contacts_register_routes(HttpServer *server, ContactsCtx *ctx)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(ctx);
    CRM_ASSERT(ctx->db != NULL);  /* NASA Rule 5: db must be initialized before routes */

    HttpRoute routes[] = {
        { HTTP_GET, "/contacts", handler_contacts_list, ctx },
        { HTTP_GET, "/contacts/new", handler_contacts_new, ctx },
        { HTTP_POST, "/contacts", handler_contacts_create, ctx },
        { HTTP_GET, "/contacts/:id/edit", handler_contacts_edit, ctx },
        { HTTP_POST, "/contacts/:id/interactions", handler_contacts_add_interaction, ctx },
        { HTTP_GET, "/contacts/:id", handler_contacts_view, ctx },
        { HTTP_PUT, "/contacts/:id", handler_contacts_update, ctx },
        { HTTP_DELETE, "/contacts/:id", handler_contacts_delete, ctx },
    };

    /* NASA Rule 2: bounded loop */
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        CRM_CHECK(http_server_add_route(server, &routes[i]));
    }

    return CRM_OK;
}
