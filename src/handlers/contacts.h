#ifndef CRM_HANDLERS_CONTACTS_H
#define CRM_HANDLERS_CONTACTS_H

/*
 * LifeCRM - Contacts Handler
 *
 * CRUD operations for contacts and interactions.
 * All endpoints return HTML (full page or HTMX fragments).
 */

#include "http/server.h"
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
    SessionStore *session_store;  /* Session store for CSRF tokens */
} ContactsCtx;

/*
 * GET /contacts - List all contacts
 * Query params: q (search), tag (filter by tag)
 */
CrmError handler_contacts_list(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /contacts/:id - View single contact
 */
CrmError handler_contacts_view(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /contacts/new - New contact form
 */
CrmError handler_contacts_new(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /contacts - Create contact
 */
CrmError handler_contacts_create(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /contacts/:id/edit - Edit contact form
 */
CrmError handler_contacts_edit(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * PUT /contacts/:id - Update contact
 */
CrmError handler_contacts_update(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * DELETE /contacts/:id - Delete contact
 */
CrmError handler_contacts_delete(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /contacts/:id/interactions - Add interaction
 */
CrmError handler_contacts_add_interaction(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * Register contact routes with server.
 */
CrmError contacts_register_routes(HttpServer *server, ContactsCtx *ctx);

#endif /* CRM_HANDLERS_CONTACTS_H */
