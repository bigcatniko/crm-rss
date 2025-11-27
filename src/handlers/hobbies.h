#ifndef CRM_HANDLERS_HOBBIES_H
#define CRM_HANDLERS_HOBBIES_H

/*
 * LifeCRM - Hobbies Handler
 *
 * Hobby tracking and activity logging.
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
} HobbiesCtx;

/*
 * GET /hobbies - List hobbies with recent activity
 */
CrmError handler_hobbies_list(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /hobbies/new - Form to create new hobby
 */
CrmError handler_hobbies_new(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /hobbies/:id - View hobby with activity log
 */
CrmError handler_hobbies_view(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /hobbies - Create hobby
 */
CrmError handler_hobbies_create(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * PUT /hobbies/:id - Update hobby
 */
CrmError handler_hobbies_update(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /hobbies/:id/edit - Edit hobby form
 */
CrmError handler_hobbies_edit(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * DELETE /hobbies/:id - Delete hobby
 */
CrmError handler_hobbies_delete(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /hobbies/:id/log - Log activity
 */
CrmError handler_hobbies_log(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * DELETE /hobbies/logs/:id - Delete hobby log entry
 */
CrmError handler_hobbies_log_delete(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /hobbies/stats - Weekly/monthly statistics
 */
CrmError handler_hobbies_stats(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * Register hobby routes with server.
 */
CrmError hobbies_register_routes(HttpServer *server, HobbiesCtx *ctx);

#endif /* CRM_HANDLERS_HOBBIES_H */
