#ifndef CRM_HANDLERS_HEALTH_H
#define CRM_HANDLERS_HEALTH_H

/*
 * LifeCRM - Health Check Handler
 *
 * Simple endpoint for monitoring/health checks.
 * Returns HTTP 200 with "OK" status.
 */

#include "http/server.h"

/*
 * Register health check route.
 *
 * @param server HTTP server
 * @return CRM_OK on success
 */
CrmError health_register_routes(HttpServer *server);

#endif /* CRM_HANDLERS_HEALTH_H */
