#ifndef CRM_HANDLERS_STATIC_H
#define CRM_HANDLERS_STATIC_H

/*
 * LifeCRM - Static File Handler
 *
 * Serves static files (CSS, JS) from the static directory.
 */

#include "http/server.h"

/*
 * Register static file routes.
 *
 * @param server HTTP server
 * @param static_dir Path to static directory
 * @return CRM_OK on success
 */
CrmError static_register_routes(HttpServer *server, const char *static_dir);

#endif /* CRM_HANDLERS_STATIC_H */
