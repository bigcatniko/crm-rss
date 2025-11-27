#ifndef CRM_HTTP_SERVER_H
#define CRM_HTTP_SERVER_H

/*
 * LifeCRM - HTTP Server
 *
 * Minimal HTTP/1.1 server. Single-threaded event loop with non-blocking I/O.
 * NASA Rule 2: All connection counts bounded by CRM_MAX_CONNECTIONS.
 */

#include <stdint.h>
#include "core/error.h"
#include "core/arena.h"
#include "core/session.h"
#include "config.h"

/* Forward declarations */
typedef struct HttpServer HttpServer;
typedef struct HttpRequest HttpRequest;
typedef struct HttpResponse HttpResponse;
struct Database;

/* HTTP methods */
typedef enum {
    HTTP_GET,
    HTTP_POST,
    HTTP_PUT,
    HTTP_DELETE,
    HTTP_PATCH,
    HTTP_HEAD,
    HTTP_OPTIONS,
} HttpMethod;

/* HTTP status codes */
typedef enum {
    HTTP_200_OK = 200,
    HTTP_201_CREATED = 201,
    HTTP_204_NO_CONTENT = 204,
    HTTP_301_MOVED = 301,
    HTTP_302_FOUND = 302,
    HTTP_304_NOT_MODIFIED = 304,
    HTTP_400_BAD_REQUEST = 400,
    HTTP_401_UNAUTHORIZED = 401,
    HTTP_403_FORBIDDEN = 403,
    HTTP_404_NOT_FOUND = 404,
    HTTP_405_METHOD_NOT_ALLOWED = 405,
    HTTP_413_TOO_LARGE = 413,
    HTTP_429_TOO_MANY_REQUESTS = 429,
    HTTP_500_INTERNAL_ERROR = 500,
    HTTP_503_UNAVAILABLE = 503,
} HttpStatus;

/* HTTP header (parsed, zero-copy pointers into request buffer) */
typedef struct {
    const char *name;       /* Header name (null-terminated) */
    const char *value;      /* Header value (null-terminated) */
} HttpHeader;

/* HTTP request (zero-copy parsing) */
struct HttpRequest {
    HttpMethod method;
    const char *uri;                        /* Request URI */
    const char *path;                       /* Path portion of URI */
    const char *query;                      /* Query string (may be NULL) */
    HttpHeader headers[CRM_MAX_HEADERS];    /* Parsed headers */
    uint32_t header_count;                  /* Number of headers */
    const char *body;                       /* Request body (may be NULL) */
    size_t body_len;                        /* Body length */
    int is_htmx;                            /* HX-Request header present */
    int http_version_major;                 /* HTTP version major (1 for HTTP/1.x) */
    int http_version_minor;                 /* HTTP version minor (0 or 1) */
    int keep_alive;                         /* Connection: keep-alive requested */
    char session_id[65];                    /* Session cookie value or empty string */
};

/* HTTP response builder */
struct HttpResponse {
    HttpStatus status;
    Arena *arena;           /* Arena for response allocations */
    char *headers_buf;      /* Header buffer */
    size_t headers_len;     /* Current header length */
    size_t headers_cap;     /* Header buffer capacity */
    char *body_buf;         /* Body buffer */
    size_t body_len;        /* Current body length */
    size_t body_cap;        /* Body buffer capacity */
    int keep_alive;         /* Whether to send Connection: keep-alive */
    /* For sendfile() optimization - static file serving */
    int file_fd;            /* File descriptor for sendfile(), -1 if not using */
    size_t file_size;       /* File size for sendfile() */
};

/* Request handler function signature */
typedef CrmError (*HttpHandler)(
    const HttpRequest *req,
    HttpResponse *resp,
    void *user_data
);

/* Route definition */
typedef struct {
    HttpMethod method;
    const char *pattern;    /* URL pattern (exact match or prefix with *) */
    HttpHandler handler;
    void *user_data;
} HttpRoute;

/*
 * Create HTTP server.
 *
 * @param arena Arena for server allocations
 * @param out_server Output server handle
 * @return CRM_OK on success
 */
CrmError http_server_create(Arena *arena, HttpServer **out_server);

/*
 * Add route to server.
 *
 * @param server Server handle
 * @param route Route definition (copied)
 * @return CRM_OK on success
 */
CrmError http_server_add_route(HttpServer *server, const HttpRoute *route);

/*
 * Start listening on port.
 *
 * @param server Server handle
 * @param port Port number
 * @return CRM_OK on success
 */
CrmError http_server_listen(HttpServer *server, int port);

/*
 * Process pending connections (non-blocking).
 * Call in main loop.
 *
 * @param server Server handle
 * @param timeout_ms Max time to wait for events (-1 for indefinite)
 * @return CRM_OK on success
 */
CrmError http_server_poll(HttpServer *server, int timeout_ms);

/*
 * Stop server and close connections.
 *
 * @param server Server handle
 */
void http_server_stop(HttpServer *server);

/*
 * Handle a connection from a worker thread.
 * Used in multi-threaded mode to process queued connections.
 *
 * @param server Server handle
 * @param client_fd Client socket file descriptor
 */
void http_server_handle_connection(HttpServer *server, int client_fd);

#if CRM_THREADING_ENABLED
#include "core/thread.h"
/*
 * Set work queue for multi-threaded mode.
 * When set, accepted connections are pushed to queue for worker threads.
 *
 * @param server Server handle
 * @param queue Work queue to use (NULL to disable)
 */
void http_server_set_work_queue(HttpServer *server, WorkQueue *queue);
#endif

/* Response helpers */
CrmError http_response_init(HttpResponse *resp, Arena *arena);
CrmError http_response_set_status(HttpResponse *resp, HttpStatus status);
CrmError http_response_add_header(HttpResponse *resp, const char *name, const char *value);
CrmError http_response_set_content_type(HttpResponse *resp, const char *content_type);
CrmError http_response_write(HttpResponse *resp, const char *data, size_t len);
CrmError http_response_write_str(HttpResponse *resp, const char *str);

/* Request helpers */
const char *http_request_get_header(const HttpRequest *req, const char *name);
CrmError http_request_get_form_value(const HttpRequest *req, const char *key, const char **out_value);

/* Session store accessor */
SessionStore *http_server_get_session_store(HttpServer *server);

/*
 * Initialize session store with database persistence.
 * Must be called after server creation and database initialization.
 *
 * @param server Server handle
 * @param db Database handle for session persistence (may be NULL)
 * @return CRM_OK on success
 */
CrmError http_server_init_sessions(HttpServer *server, struct Database *db);

/* Rate limiter configuration */
#include "http/ratelimit.h"

/*
 * Set rate limiter for server.
 * Call after http_server_create() to enable per-IP rate limiting.
 *
 * @param server Server handle
 * @param rate_limiter Rate limiter instance (NULL to disable)
 */
void http_server_set_rate_limiter(HttpServer *server, RateLimiter *rate_limiter);

#endif /* CRM_HTTP_SERVER_H */
