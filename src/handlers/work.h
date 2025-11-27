#ifndef CRM_HANDLERS_WORK_H
#define CRM_HANDLERS_WORK_H

/*
 * LifeCRM - Work/Projects Handler
 *
 * Project and task management.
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
} WorkCtx;

/*
 * GET /work - List projects
 * Query params: status (active/completed/all)
 */
CrmError handler_work_list(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /work/:id - View project with tasks
 */
CrmError handler_work_view(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /work - Create project
 */
CrmError handler_work_create(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /work/new - New project form
 */
CrmError handler_work_new(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /work/:id/edit - Edit project form
 */
CrmError handler_work_edit(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * PUT /work/:id - Update project
 */
CrmError handler_work_update(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * DELETE /work/:id - Archive project
 */
CrmError handler_work_archive(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * DELETE /work/:id/permanent - Delete project permanently
 */
CrmError handler_work_delete(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /work/:id/tasks - Add task to project
 */
CrmError handler_work_add_task(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /work/tasks/:id/toggle - Toggle task completion
 */
CrmError handler_work_toggle_task(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * DELETE /work/tasks/:id - Delete task
 */
CrmError handler_work_delete_task(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /work/tasks/:id/edit - Edit task form
 */
CrmError handler_work_edit_task(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * PUT /work/tasks/:id - Update task
 */
CrmError handler_work_update_task(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /work/today - Today's tasks across all projects
 */
CrmError handler_work_today(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * Register work routes with server.
 */
CrmError work_register_routes(HttpServer *server, WorkCtx *ctx);

#endif /* CRM_HANDLERS_WORK_H */
