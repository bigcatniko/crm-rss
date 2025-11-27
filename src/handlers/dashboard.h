#ifndef CRM_HANDLERS_DASHBOARD_H
#define CRM_HANDLERS_DASHBOARD_H

/*
 * LifeCRM - Dashboard Handler
 *
 * Main dashboard showing overview of all domains:
 * - Recent contacts/interactions
 * - Active tasks
 * - Recent hobby activity
 * - Unread feed items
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
} DashboardCtx;

/*
 * GET / - Main dashboard page
 * Returns full page or fragment based on HX-Request header.
 */
CrmError handler_dashboard(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * Register dashboard routes with server.
 */
CrmError dashboard_register_routes(HttpServer *server, DashboardCtx *ctx);

#endif /* CRM_HANDLERS_DASHBOARD_H */
