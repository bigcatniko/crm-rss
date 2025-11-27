#ifndef CRM_HANDLERS_FEEDS_H
#define CRM_HANDLERS_FEEDS_H

/*
 * LifeCRM - RSS Feeds Handler
 *
 * RSS/Atom feed management and reading.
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
} FeedsCtx;

/*
 * GET /feeds - List feeds and unread counts
 */
CrmError handler_feeds_list(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /feeds/:id - View feed items
 * Query params: unread_only (1/0), page
 */
CrmError handler_feeds_view(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /feeds/all - All items across feeds
 * Query params: unread_only (1/0), page
 */
CrmError handler_feeds_all(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * GET /feeds/starred - Starred items
 */
CrmError handler_feeds_starred(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /feeds - Subscribe to new feed
 */
CrmError handler_feeds_subscribe(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * DELETE /feeds/:id - Unsubscribe from feed
 */
CrmError handler_feeds_unsubscribe(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /feeds/:id/refresh - Manually refresh feed
 */
CrmError handler_feeds_refresh(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /feeds/items/:id/read - Mark item as read
 */
CrmError handler_feeds_mark_read(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /feeds/items/:id/unread - Mark item as unread
 */
CrmError handler_feeds_mark_unread(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /feeds/items/:id/star - Toggle star on item
 */
CrmError handler_feeds_toggle_star(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * POST /feeds/:id/mark-all-read - Mark all items in feed as read
 */
CrmError handler_feeds_mark_all_read(const HttpRequest *req, HttpResponse *resp, void *user_data);

/*
 * Register feed routes with server.
 */
CrmError feeds_register_routes(HttpServer *server, FeedsCtx *ctx);

#endif /* CRM_HANDLERS_FEEDS_H */
