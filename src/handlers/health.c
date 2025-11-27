/*
 * LifeCRM - Health Check Handler Implementation
 *
 * Minimal health endpoint for monitoring.
 * NASA Rule 4: All functions <60 lines.
 * NASA Rule 6: No global state - stateless handler.
 */

#include "handlers/health.h"
#include "http/server.h"
#include "core/error.h"

#include <string.h>

/*
 * Health check handler - returns HTTP 200 with "OK".
 *
 * @param req HTTP request (unused but required by signature)
 * @param resp HTTP response to populate
 * @param user_data Handler context (NULL for health check)
 * @return CRM_OK on success
 *
 * @pre req != NULL && resp != NULL
 * @post on CRM_OK: response contains status 200 and "OK" body
 */
static CrmError handler_health(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);

    /* user_data intentionally unused - health check is stateless */
    (void)user_data;

    /* Set status to 200 OK */
    CRM_CHECK(http_response_set_status(resp, HTTP_200_OK));

    /* Set content type */
    CRM_CHECK(http_response_set_content_type(resp, "text/plain; charset=utf-8"));

    /* Write simple OK response */
    const char *ok_msg = "OK";
    CRM_CHECK(http_response_write_str(resp, ok_msg));

    CRM_ASSERT(resp->status == HTTP_200_OK);
    CRM_ASSERT(resp->body_len > 0);

    return CRM_OK;
}

/*
 * Register health check route.
 * NASA Rule 4: <60 lines.
 */
CrmError health_register_routes(HttpServer *server)
{
    CRM_CHECK_NULL(server);

    /* Register GET /health route */
    HttpRoute route = {
        .method = HTTP_GET,
        .pattern = "/health",
        .handler = handler_health,
        .user_data = NULL  /* Stateless - no context needed */
    };
    CRM_CHECK(http_server_add_route(server, &route));

    CRM_ASSERT(server != NULL);
    return CRM_OK;
}
