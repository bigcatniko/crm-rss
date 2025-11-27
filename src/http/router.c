/*
 * LifeCRM - HTTP Router Implementation
 *
 * Pattern matching with path parameter extraction.
 * NASA Rule 2: Route count bounded by MAX_ROUTES.
 */

#include "http/router.h"
#include "util/string.h"

#include <string.h>

CrmError router_init(Router *router)
{
    CRM_CHECK_NULL(router);

    memset(router, 0, sizeof(Router));
    router->route_count = 0;

    CRM_ASSERT(router->route_count == 0);
    return CRM_OK;
}

CrmError router_add(Router *router, HttpMethod method, const char *pattern,
                    HttpHandler handler, void *user_data)
{
    CRM_CHECK_NULL(router);
    CRM_CHECK_NULL(pattern);
    CRM_CHECK_NULL(handler);

    if (router->route_count >= MAX_ROUTES) {
        return CRM_ERR_OVERFLOW;
    }

    HttpRoute *route = &router->routes[router->route_count];
    route->method = method;
    route->pattern = pattern;
    route->handler = handler;
    route->user_data = user_data;

    router->route_count++;

    CRM_ASSERT(router->route_count <= MAX_ROUTES);
    return CRM_OK;
}

/* Helper: Extract path parameter value from path */
static void extract_path_param(const char **pp, char **rp,
                                PathParam *params, size_t max_params, size_t *out_count)
{
    CRM_ASSERT(pp != NULL && *pp != NULL);
    CRM_ASSERT(rp != NULL && *rp != NULL);
    CRM_ASSERT(params != NULL);
    CRM_ASSERT(out_count != NULL);

    (*pp)++;  /* Skip ':' */

    const char *name_start = *pp;
    while (**pp && **pp != '/') {
        (*pp)++;
    }
    (void)((*pp) - name_start);

    char *value_start = *rp;
    while (**rp && **rp != '/') {
        (*rp)++;
    }

    char saved = **rp;
    if (**rp == '/') {
        **rp = '\0';
    }

    if (*out_count < max_params) {
        params[*out_count].name = name_start;
        params[*out_count].value = value_start;
        (*out_count)++;
    }

    if (saved == '/') {
        **rp = saved;
    }
}

/*
 * Match pattern with proper null-termination of parameters.
 */
static int match_pattern_safe(const char *pattern, char *path,
                              PathParam *params, size_t max_params, size_t *out_count)
{
    CRM_ASSERT(pattern != NULL);
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(params != NULL);
    CRM_ASSERT(out_count != NULL);

    *out_count = 0;

    size_t pattern_len = strlen(pattern);

    if (pattern_len > 0 && pattern[pattern_len - 1] == '*') {
        return strncmp(pattern, path, pattern_len - 1) == 0;
    }

    const char *pp = pattern;
    char *rp = path;

    while (*pp && *rp) {
        if (*pp == ':') {
            extract_path_param(&pp, &rp, params, max_params, out_count);
            continue;
        }

        if (*pp != *rp) {
            return 0;
        }

        pp++;
        rp++;
    }

    return (*pp == '\0' && *rp == '\0');
}

CrmError router_match(const Router *router, HttpMethod method, const char *path,
                      RouteMatch *out_match)
{
    CRM_CHECK_NULL(router);
    CRM_CHECK_NULL(path);
    CRM_CHECK_NULL(out_match);

    memset(out_match, 0, sizeof(RouteMatch));

    /* Make mutable copy of path for parameter extraction */
    char path_copy[CRM_MAX_URI_LENGTH];
    size_t path_len = strlen(path);

    if (path_len >= sizeof(path_copy)) {
        return CRM_ERR_NOT_FOUND;
    }
    memcpy(path_copy, path, path_len + 1);

    /* Search routes - NASA Rule 2: bounded */
    for (size_t i = 0; i < router->route_count && i < MAX_ROUTES; i++) {
        const HttpRoute *route = &router->routes[i];

        /* Check method */
        if (route->method != method) {
            continue;
        }

        /* Try to match pattern */
        size_t param_count = 0;

        /* Reset path copy for each attempt */
        memcpy(path_copy, path, path_len + 1);

        if (match_pattern_safe(route->pattern, path_copy, out_match->params,
                               MAX_PATH_PARAMS, &param_count)) {
            out_match->route = route;
            out_match->param_count = param_count;
            return CRM_OK;
        }
    }

    return CRM_ERR_NOT_FOUND;
}
