#ifndef CRM_HTTP_ROUTER_H
#define CRM_HTTP_ROUTER_H

/*
 * LifeCRM - HTTP Router
 *
 * URL pattern matching and request routing.
 * Supports exact matches, prefix matches, and path parameters.
 *
 * Pattern syntax:
 *   /contacts          - Exact match
 *   /contacts/ *       - Prefix match (wildcard)
 *   /contacts/:id      - Path parameter (extracted to params)
 */

#include "core/error.h"
#include "server.h"

/* Maximum routes */
#define MAX_ROUTES 128

/* Maximum path parameters */
#define MAX_PATH_PARAMS 8

/* Path parameter */
typedef struct {
    const char *name;   /* Parameter name (e.g., "id") */
    const char *value;  /* Extracted value */
} PathParam;

/* Route match result */
typedef struct {
    const HttpRoute *route;
    PathParam params[MAX_PATH_PARAMS];
    size_t param_count;
} RouteMatch;

/* Router state */
typedef struct {
    HttpRoute routes[MAX_ROUTES];
    size_t route_count;
} Router;

/*
 * Initialize router.
 *
 * @param router Router to initialize
 * @return CRM_OK on success
 */
CrmError router_init(Router *router);

/*
 * Add route to router.
 *
 * @param router Router instance
 * @param method HTTP method
 * @param pattern URL pattern
 * @param handler Handler function
 * @param user_data Data passed to handler
 * @return CRM_OK on success, CRM_ERR_OVERFLOW if too many routes
 */
CrmError router_add(Router *router, HttpMethod method, const char *pattern,
                    HttpHandler handler, void *user_data);

/*
 * Match request to route.
 *
 * @param router Router instance
 * @param method Request method
 * @param path Request path
 * @param out_match Output match result
 * @return CRM_OK on match, CRM_ERR_NOT_FOUND if no match
 */
CrmError router_match(const Router *router, HttpMethod method, const char *path,
                      RouteMatch *out_match);

/*
 * Convenience macros for adding routes.
 */
#define ROUTER_GET(r, pattern, handler, data) \
    router_add((r), HTTP_GET, (pattern), (handler), (data))

#define ROUTER_POST(r, pattern, handler, data) \
    router_add((r), HTTP_POST, (pattern), (handler), (data))

#define ROUTER_PUT(r, pattern, handler, data) \
    router_add((r), HTTP_PUT, (pattern), (handler), (data))

#define ROUTER_DELETE(r, pattern, handler, data) \
    router_add((r), HTTP_DELETE, (pattern), (handler), (data))

#endif /* CRM_HTTP_ROUTER_H */
