/*
 * LifeCRM - HTTP Server Implementation
 */

#define _GNU_SOURCE
#define _DEFAULT_SOURCE

#include "http/server.h"
#include "http/router.h"
#include "http/parser.h"
#include "http/response.h"
#include "http/ratelimit.h"
#include "core/arena.h"
#include "core/pool.h"
#include "core/timeout_heap.h"
#include "db/sqlite.h"
#include "util/log.h"
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <time.h>

#ifdef __linux__
#include <sys/epoll.h>
#include <sys/sendfile.h>
#endif

#include <sys/uio.h>

#if CRM_THREADING_ENABLED
#include "core/thread.h"
#endif

typedef enum {
    CONN_READING,
    CONN_WRITING,
    CONN_CLOSED
} ConnState;

#define CRM_MAX_EPOLL_EVENTS 64
typedef struct {
    int fd;
    ConnState state;
    char recv_buf[CRM_MAX_HEADER_SIZE + CRM_MAX_BODY_SIZE];
    size_t recv_len;
    char send_buf[CRM_RESPONSE_BUF_SIZE];
    size_t send_len;
    size_t send_offset;
    time_t last_activity;
    int keep_alive;
    int requests_served;
    char client_ip[64];
    const char *response_headers;
    size_t headers_len;
    const char *response_body;
    size_t body_len;
    int file_fd;
    size_t file_size;
    size_t file_offset;
} Connection;
struct HttpServer {
    int listen_fd;
    Arena *arena;
    Router router;

#ifdef __linux__
    int epoll_fd;
#endif

    Connection connections[CRM_MAX_CONNECTIONS];
    int active_fds[CRM_MAX_CONNECTIONS];
    size_t connection_count;

    int fd_index[CRM_MAX_FD];

    int conn_free_head;
    int conn_next_free[CRM_MAX_CONNECTIONS];

    TimeoutHeap timeout_heap;

    uint8_t request_arena_storage[CRM_REQUEST_ARENA_SIZE];
    Arena request_arena;

    SessionStore *session_store;

    RateLimiter *rate_limiter;

#if CRM_THREADING_ENABLED
    WorkQueue *work_queue;
#endif
};

static CrmError set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags == -1) {
        return CRM_ERR_IO_FAILED;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) == -1) {
        return CRM_ERR_IO_FAILED;
    }
    return CRM_OK;
}

static void init_server_structures(HttpServer *server)
{
    CRM_ASSERT(server != NULL);

    for (size_t i = 0; i < CRM_MAX_FD; i++) {
        server->fd_index[i] = -1;
    }

    server->conn_free_head = 0;
    for (size_t i = 0; i < CRM_MAX_CONNECTIONS - 1; i++) {
        server->conn_next_free[i] = (int)(i + 1);
    }
    server->conn_next_free[CRM_MAX_CONNECTIONS - 1] = -1;

    timeout_heap_init(&server->timeout_heap);
}

static CrmError init_server_subsystems(HttpServer *server)
{
    CRM_ASSERT(server != NULL);

    CRM_CHECK(router_init(&server->router));

    CRM_CHECK(arena_init(&server->request_arena,
                         server->request_arena_storage,
                         sizeof(server->request_arena_storage)));

    CrmError err = session_store_create(NULL, &server->session_store);
    if (err != CRM_OK) {
        return err;
    }
    CRM_ASSERT(server->session_store != NULL);

    err = ratelimit_create(&server->rate_limiter,
                           CRM_RATELIMIT_REQUESTS_PER_SEC,
                           CRM_RATELIMIT_BURST_SIZE,
                           CRM_RATELIMIT_MAX_CLIENTS);
    if (err != CRM_OK) {
        return err;
    }
    CRM_ASSERT(server->rate_limiter != NULL);

    return CRM_OK;
}

CrmError http_server_create(Arena *arena, HttpServer **out_server)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(out_server);

    HttpServer *server = ARENA_ALLOC(arena, HttpServer);
    if (server == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    memset(server, 0, sizeof(HttpServer));
    server->arena = arena;
    server->listen_fd = -1;

#ifdef __linux__
    server->epoll_fd = -1;
#endif

    init_server_structures(server);

    CRM_CHECK(init_server_subsystems(server));

    *out_server = server;

    CRM_ASSERT(*out_server != NULL);
    return CRM_OK;
}

CrmError http_server_add_route(HttpServer *server, const HttpRoute *route)
{
    CRM_CHECK_NULL(server);
    CRM_CHECK_NULL(route);

    return router_add(&server->router, route->method, route->pattern,
                      route->handler, route->user_data);
}

static CrmError setup_listen_socket(HttpServer *server, int port)
{
    CRM_ASSERT(server != NULL);

    server->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server->listen_fd < 0) {
        log_error("Failed to create socket: %s", strerror(errno));
        return CRM_ERR_IO_FAILED;
    }

    int opt = 1;
    if (setsockopt(server->listen_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
        log_warn("Failed to set SO_REUSEADDR: %s", strerror(errno));
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);

    if (bind(server->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        log_error("Failed to bind to port %d: %s", port, strerror(errno));
        close(server->listen_fd);
        server->listen_fd = -1;
        return CRM_ERR_IO_FAILED;
    }

    if (listen(server->listen_fd, CRM_LISTEN_BACKLOG) < 0) {
        log_error("Failed to listen: %s", strerror(errno));
        close(server->listen_fd);
        server->listen_fd = -1;
        return CRM_ERR_IO_FAILED;
    }

    return set_nonblocking(server->listen_fd);
}

#ifdef __linux__
static CrmError setup_epoll(HttpServer *server)
{
    CRM_ASSERT(server != NULL);

    server->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    if (server->epoll_fd < 0) {
        log_error("Failed to create epoll instance: %s", strerror(errno));
        close(server->listen_fd);
        server->listen_fd = -1;
        return CRM_ERR_IO_FAILED;
    }

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = server->listen_fd;
    if (epoll_ctl(server->epoll_fd, EPOLL_CTL_ADD, server->listen_fd, &ev) < 0) {
        log_error("Failed to add listen socket to epoll: %s", strerror(errno));
        close(server->epoll_fd);
        close(server->listen_fd);
        server->epoll_fd = -1;
        server->listen_fd = -1;
        return CRM_ERR_IO_FAILED;
    }

    return CRM_OK;
}
#endif

CrmError http_server_listen(HttpServer *server, int port)
{
    CRM_CHECK_NULL(server);
    CRM_ASSERT(port > 0 && port <= 65535);

    CRM_CHECK(setup_listen_socket(server, port));

#ifdef __linux__
    CRM_CHECK(setup_epoll(server));
#endif

    log_info("Server listening on port %d", port);

    CRM_ASSERT(server->listen_fd >= 0);
    return CRM_OK;
}

static int get_free_connection_index(HttpServer *server)
{
    CRM_ASSERT(server != NULL);

    if (server->conn_free_head < 0) {
        return -1;
    }

    int idx = server->conn_free_head;
    server->conn_free_head = server->conn_next_free[idx];
    return idx;
}

static int setup_client_socket(HttpServer *server, int client_fd)
{
    if (server->connection_count >= CRM_MAX_CONNECTIONS) {
        log_warn("Connection limit reached, rejecting");
        return -1;
    }

    if (set_nonblocking(client_fd) != CRM_OK) {
        return -1;
    }

    int nodelay = 1;
    (void)setsockopt(client_fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    if (client_fd >= CRM_MAX_FD) {
        log_warn("fd %d exceeds CRM_MAX_FD (%d), rejecting", client_fd, CRM_MAX_FD);
        return -1;
    }
    return 0;
}

static int init_connection_slot(HttpServer *server, int client_fd,
                                 const char *client_ip)
{
    CRM_ASSERT(client_ip != NULL);

    int conn_idx = get_free_connection_index(server);
    if (conn_idx < 0) {
        return -1;
    }

    Connection *conn = &server->connections[conn_idx];
    memset(conn, 0, sizeof(Connection));
    conn->fd = client_fd;
    conn->state = CONN_READING;
    conn->last_activity = time(NULL);
    server->fd_index[client_fd] = conn_idx;

    strncpy(conn->client_ip, client_ip, sizeof(conn->client_ip) - 1);
    conn->client_ip[sizeof(conn->client_ip) - 1] = '\0';

    time_t timeout_expiry = conn->last_activity + (CRM_READ_TIMEOUT_MS / 1000);
    (void)timeout_heap_push(&server->timeout_heap, conn_idx, timeout_expiry);

#ifdef __linux__
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = client_fd;
    if (epoll_ctl(server->epoll_fd, EPOLL_CTL_ADD, client_fd, &ev) < 0) {
        log_warn("Failed to add connection to epoll: %s", strerror(errno));
        conn->fd = 0;
        server->fd_index[client_fd] = -1;
        return -1;
    }
#endif

    server->connection_count++;
    return 0;
}

static int check_rate_limit(HttpServer *server, int client_fd, const char *client_ip)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(client_ip != NULL);

    if (server->rate_limiter == NULL) {
        return 0;
    }

    if (!ratelimit_allow(server->rate_limiter, client_ip)) {
        log_warn("Rate limit exceeded for %s, rejecting connection", client_ip);
        const char *response_429 =
            "HTTP/1.1 429 Too Many Requests\r\n"
            "Content-Type: text/plain\r\n"
            "Connection: close\r\n"
            "Content-Length: 19\r\n"
            "\r\n"
            "Too Many Requests\n";
        (void)write(client_fd, response_429, strlen(response_429));
        return -1;
    }

    return 0;
}

static void accept_connection(HttpServer *server)
{
    CRM_ASSERT(server != NULL);

    struct sockaddr_in client_addr;
    socklen_t addr_len = sizeof(client_addr);

    int client_fd = accept(server->listen_fd, (struct sockaddr *)&client_addr, &addr_len);
    if (client_fd < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            log_warn("Accept failed: %s", strerror(errno));
        }
        return;
    }

    const char *client_ip = inet_ntoa(client_addr.sin_addr);

    log_debug("Accepted connection from %s:%d (fd=%d)",
              client_ip, ntohs(client_addr.sin_port), client_fd);

    if (check_rate_limit(server, client_fd, client_ip) < 0) {
        close(client_fd);
        return;
    }

#if CRM_THREADING_ENABLED
    if (server->work_queue != NULL) {
        if (setup_client_socket(server, client_fd) < 0) {
            close(client_fd);
            return;
        }
        WorkItem item = { .client_fd = client_fd, .user_data = server };
        if (work_queue_push(server->work_queue, &item) != CRM_OK) {
            log_warn("Work queue full, rejecting connection");
            close(client_fd);
        }
        return;
    }
#endif

    if (setup_client_socket(server, client_fd) < 0 ||
        init_connection_slot(server, client_fd, client_ip) < 0) {
        close(client_fd);
    }
}

static void close_connection(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);

    if (conn->fd > 0) {
        int fd = conn->fd;
        int conn_idx = -1;

        if (fd < CRM_MAX_FD) {
            conn_idx = server->fd_index[fd];
        }

#ifdef __linux__
        (void)epoll_ctl(server->epoll_fd, EPOLL_CTL_DEL, fd, NULL);
#endif
        if (fd < CRM_MAX_FD) {
            server->fd_index[fd] = -1;
        }

        if (conn_idx >= 0) {
            (void)timeout_heap_remove(&server->timeout_heap, conn_idx);
        }

        if (conn->file_fd >= 0) {
            close(conn->file_fd);
            conn->file_fd = -1;
        }

        close(fd);
        conn->fd = 0;
        conn->state = CONN_CLOSED;
        server->connection_count--;

        if (conn_idx >= 0 && conn_idx < CRM_MAX_CONNECTIONS) {
            server->conn_next_free[conn_idx] = server->conn_free_head;
            server->conn_free_head = conn_idx;
        }
    }
}

static void check_timeouts(HttpServer *server)
{
    CRM_ASSERT(server != NULL);

    time_t now = time(NULL);
    TimeoutEntry entry;

    for (size_t i = 0; i < CRM_MAX_CONNECTIONS; i++) {
        if (!timeout_heap_peek(&server->timeout_heap, &entry)) {
            break;
        }

        if (entry.expiry > now) {
            break;
        }

        (void)timeout_heap_pop(&server->timeout_heap, &entry);

        if (entry.conn_index >= 0 && entry.conn_index < CRM_MAX_CONNECTIONS) {
            Connection *conn = &server->connections[entry.conn_index];
            if (conn->fd > 0) {
                log_warn("Connection timeout (fd=%d, state=%d, idle=%ld sec)",
                         conn->fd, conn->state, (long)(now - conn->last_activity));
                close_connection(server, conn);
            }
        }
    }

    CRM_ASSERT(timeout_heap_size(&server->timeout_heap) <= CRM_MAX_CONNECTIONS);
}

static void handle_request_session(HttpServer *server, HttpRequest *req,
                                   HttpResponse *resp)
{
    Session *session = NULL;
    CRM_ASSERT(server->session_store != NULL);

    const char *session_id_from_cookie = (req->session_id[0] != '\0') ? req->session_id : NULL;
    CrmError err = session_get_or_create(server->session_store, session_id_from_cookie, &session);

    if (err == CRM_OK && session != NULL) {
        CRM_ASSERT(session->active);
        int new_session = (session_id_from_cookie == NULL ||
                          strncmp(session->session_id, req->session_id, 64) != 0);
        if (new_session) {
            err = http_response_set_session_cookie(resp, session->session_id);
            if (err != CRM_OK) {
                log_warn("Failed to set session cookie: %s", crm_error_str(err));
            }
            strncpy(req->session_id, session->session_id, sizeof(req->session_id) - 1);
            req->session_id[sizeof(req->session_id) - 1] = '\0';
        }
    } else if (err == CRM_ERR_OVERFLOW) {
        log_warn("Session store full, continuing without session");
    } else {
        log_warn("Failed to get/create session: %s", crm_error_str(err));
    }
}

static void add_ratelimit_headers(HttpServer *server, HttpResponse *resp,
                                  const char *client_ip)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(resp != NULL);

    if (server->rate_limiter == NULL || client_ip == NULL) {
        return;
    }

    int limit = ratelimit_get_limit(server->rate_limiter);
    int remaining = ratelimit_remaining(server->rate_limiter, client_ip);
    int reset_sec = ratelimit_reset_seconds(server->rate_limiter, client_ip);

    char limit_buf[32];
    int n = snprintf(limit_buf, sizeof(limit_buf), "%d", limit);
    if (n > 0 && (size_t)n < sizeof(limit_buf)) {
        (void)http_response_add_header(resp, "X-RateLimit-Limit", limit_buf);
    }

    char remaining_buf[32];
    n = snprintf(remaining_buf, sizeof(remaining_buf), "%d", remaining);
    if (n > 0 && (size_t)n < sizeof(remaining_buf)) {
        (void)http_response_add_header(resp, "X-RateLimit-Remaining", remaining_buf);
    }

    char reset_buf[32];
    n = snprintf(reset_buf, sizeof(reset_buf), "%d", reset_sec);
    if (n > 0 && (size_t)n < sizeof(reset_buf)) {
        (void)http_response_add_header(resp, "X-RateLimit-Reset", reset_buf);
    }
}

static void dispatch_request(HttpServer *server, const HttpRequest *req, HttpResponse *resp)
{
    RouteMatch match;
    CrmError err = router_match(&server->router, req->method, req->path, &match);

    if (err == CRM_OK && match.route != NULL) {
        err = match.route->handler(req, resp, match.route->user_data);
        if (err != CRM_OK) {
            log_error("Handler error: %s", crm_error_str(err));
            (void)http_response_error(resp, HTTP_500_INTERNAL_ERROR, NULL, req);
        }
    } else {
        (void)http_response_not_found(resp, req);
    }
}

/* Helper: Build response using writev-optimized approach */
static int finalize_response(HttpServer *server, Connection *conn, HttpResponse *resp)
{
    const char *headers;
    size_t headers_len;
    const char *body;
    size_t body_len;

    CrmError err = http_response_build_iovec(resp, &headers, &headers_len, &body, &body_len);
    if (err != CRM_OK) {
        return -1;
    }

    if (resp->file_fd >= 0) {
        conn->response_headers = headers;
        conn->headers_len = headers_len;
        conn->response_body = NULL;
        conn->body_len = 0;
        conn->file_fd = resp->file_fd;
        conn->file_size = resp->file_size;
        conn->file_offset = 0;
        conn->send_len = headers_len + resp->file_size;
        conn->send_offset = 0;
    } else {
        size_t total_len = headers_len + body_len;
        if (total_len > CRM_RESPONSE_BUF_SIZE) {
            log_error("Response too large: %zu > %d", total_len, CRM_RESPONSE_BUF_SIZE);
            (void)http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Response too large", NULL);
            err = http_response_build_iovec(resp, &headers, &headers_len, &body, &body_len);
            if (err != CRM_OK || (headers_len + body_len) > CRM_RESPONSE_BUF_SIZE) {
                return -1;
            }
        }

        conn->response_headers = headers;
        conn->headers_len = headers_len;
        conn->response_body = body;
        conn->body_len = body_len;
        conn->file_fd = -1;
        conn->send_len = total_len;
        conn->send_offset = 0;
    }

    conn->state = CONN_WRITING;

#ifdef __linux__
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLOUT | EPOLLET;
    ev.data.fd = conn->fd;
    if (epoll_ctl(server->epoll_fd, EPOLL_CTL_MOD, conn->fd, &ev) < 0) {
        log_warn("Failed to modify epoll events: %s", strerror(errno));
    }
#endif
    return 0;
}

static void process_request(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);

    arena_reset(&server->request_arena);

    HttpRequest req;
    if (http_parse_request(conn->recv_buf, conn->recv_len, &req) != CRM_OK) {
        log_warn("Failed to parse request");
        close_connection(server, conn);
        return;
    }

    (void)http_apply_method_override(&req, &server->request_arena);

    HttpResponse resp;
    if (http_response_init(&resp, &server->request_arena) != CRM_OK) {
        close_connection(server, conn);
        return;
    }

    resp.keep_alive = req.keep_alive && (conn->requests_served < CRM_KEEPALIVE_MAX_REQUESTS);
    conn->keep_alive = resp.keep_alive;

    handle_request_session(server, &req, &resp);

    add_ratelimit_headers(server, &resp, conn->client_ip);

    dispatch_request(server, &req, &resp);

    if (finalize_response(server, conn, &resp) < 0) {
        close_connection(server, conn);
        return;
    }

    log_debug("Request: %s %s -> %d", req.method == HTTP_GET ? "GET" : "POST",
              req.path, resp.status);
}

static void update_connection_timeout(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);

    if (conn->fd <= 0 || conn->fd >= CRM_MAX_FD) {
        return;
    }

    int conn_idx = server->fd_index[conn->fd];
    if (conn_idx < 0) {
        return;
    }

    time_t timeout_sec = (conn->state == CONN_READING) ?
                         (CRM_READ_TIMEOUT_MS / 1000) : (CRM_WRITE_TIMEOUT_MS / 1000);
    time_t new_expiry = conn->last_activity + timeout_sec;

    (void)timeout_heap_update(&server->timeout_heap, conn_idx, new_expiry);
}

static void handle_read(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);

    size_t space = sizeof(conn->recv_buf) - conn->recv_len - 1;
    if (space == 0) {
        log_warn("Request too large");
        close_connection(server, conn);
        return;
    }

    ssize_t n = read(conn->fd, conn->recv_buf + conn->recv_len, space);

    if (n < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            close_connection(server, conn);
        }
        return;
    }

    if (n == 0) {
        close_connection(server, conn);
        return;
    }

    conn->recv_len += (size_t)n;
    conn->recv_buf[conn->recv_len] = '\0';
    conn->last_activity = time(NULL);
    update_connection_timeout(server, conn);

    if (conn->recv_len >= 4) {
        const char *end = conn->recv_buf + conn->recv_len - 4;
        if (end[0] == '\r' && end[1] == '\n' && end[2] == '\r' && end[3] == '\n') {
            process_request(server, conn);
        }
    }
}

static void reset_for_keepalive(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);

    conn->recv_len = 0;
    conn->send_len = 0;
    conn->send_offset = 0;
    conn->state = CONN_READING;
    conn->last_activity = time(NULL);
    update_connection_timeout(server, conn);

#ifdef __linux__
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN | EPOLLET;
    ev.data.fd = conn->fd;
    if (epoll_ctl(server->epoll_fd, EPOLL_CTL_MOD, conn->fd, &ev) < 0) {
        log_warn("Failed to modify epoll events: %s", strerror(errno));
    }
#endif
}

static void finish_write(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);

    if (conn->keep_alive && conn->requests_served < CRM_KEEPALIVE_MAX_REQUESTS) {
        reset_for_keepalive(server, conn);
    } else {
        close_connection(server, conn);
    }
}

static ssize_t send_file_headers(Connection *conn)
{
    CRM_ASSERT(conn != NULL);
    CRM_ASSERT(conn->send_offset < conn->headers_len);

    return write(conn->fd, conn->response_headers + conn->send_offset,
                 conn->headers_len - conn->send_offset);
}

#ifdef __linux__
static ssize_t send_file_content_linux(Connection *conn)
{
    CRM_ASSERT(conn != NULL);
    CRM_ASSERT(conn->send_offset >= conn->headers_len);

    off_t offset = (off_t)conn->file_offset;
    ssize_t n = sendfile(conn->fd, conn->file_fd, &offset,
                        conn->file_size - conn->file_offset);
    if (n > 0) {
        conn->file_offset = (size_t)offset;
    }
    return n;
}
#else
static ssize_t send_file_content_fallback(Connection *conn)
{
    CRM_ASSERT(conn != NULL);

    char buf[8192];
    size_t to_read = conn->file_size - conn->file_offset;
    if (to_read > sizeof(buf)) to_read = sizeof(buf);

    ssize_t nread = read(conn->file_fd, buf, to_read);
    if (nread <= 0) {
        return nread;
    }

    ssize_t n = write(conn->fd, buf, (size_t)nread);
    if (n > 0) {
        conn->file_offset += (size_t)n;
    }
    return n;
}
#endif

static ssize_t handle_file_write(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);
    CRM_ASSERT(conn->file_fd >= 0);

    ssize_t n;

    if (conn->send_offset < conn->headers_len) {
        n = send_file_headers(conn);
    } else {
#ifdef __linux__
        n = send_file_content_linux(conn);
#else
        n = send_file_content_fallback(conn);
#endif
    }

    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        if (conn->file_fd >= 0) close(conn->file_fd);
        conn->file_fd = -1;
        close_connection(server, conn);
    }

    return n;
}

static int build_writev_iovec(Connection *conn, struct iovec *iov)
{
    CRM_ASSERT(conn != NULL);
    CRM_ASSERT(iov != NULL);

    int iov_count = 0;

    if (conn->send_offset < conn->headers_len) {
        iov[iov_count].iov_base = (void *)(conn->response_headers + conn->send_offset);
        iov[iov_count].iov_len = conn->headers_len - conn->send_offset;
        iov_count++;

        if (conn->body_len > 0) {
            iov[iov_count].iov_base = (void *)conn->response_body;
            iov[iov_count].iov_len = conn->body_len;
            iov_count++;
        }
    } else {
        size_t body_offset = conn->send_offset - conn->headers_len;
        if (body_offset < conn->body_len) {
            iov[0].iov_base = (void *)(conn->response_body + body_offset);
            iov[0].iov_len = conn->body_len - body_offset;
            iov_count = 1;
        }
    }

    return iov_count;
}

static ssize_t handle_normal_write(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);
    CRM_ASSERT(conn->file_fd < 0);

    struct iovec iov[2];
    int iov_count = build_writev_iovec(conn, iov);

    if (iov_count == 0) {
        finish_write(server, conn);
        return 0;
    }

    ssize_t n = writev(conn->fd, iov, iov_count);

    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        close_connection(server, conn);
    }

    return n;
}

static void handle_write(HttpServer *server, Connection *conn)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);

    size_t remaining = conn->send_len - conn->send_offset;
    if (remaining == 0) {
        conn->requests_served++;
        finish_write(server, conn);
        return;
    }

    ssize_t n;

    if (conn->file_fd >= 0) {
        n = handle_file_write(server, conn);
    } else {
        n = handle_normal_write(server, conn);
    }

    if (n <= 0) {
        return;
    }

    conn->send_offset += (size_t)n;
    conn->last_activity = time(NULL);
    update_connection_timeout(server, conn);

    if (conn->send_offset >= conn->send_len) {
        if (conn->file_fd >= 0) {
            close(conn->file_fd);
            conn->file_fd = -1;
        }
        finish_write(server, conn);
    }
}

static inline Connection *find_connection_by_fd(HttpServer *server, int fd)
{
    CRM_ASSERT(server != NULL);

    if (fd >= 0 && fd < CRM_MAX_FD) {
        int idx = server->fd_index[fd];
        if (idx >= 0 && idx < CRM_MAX_CONNECTIONS) {
            Connection *conn = &server->connections[idx];
            if (conn->fd == fd) {
                return conn;
            }
        }
    }
    return NULL;
}

#ifdef __linux__
static void handle_epoll_connection_event(HttpServer *server, Connection *conn, uint32_t ev)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(conn != NULL);

    if (ev & (EPOLLERR | EPOLLHUP)) {
        close_connection(server, conn);
        return;
    }

    if (ev & EPOLLIN) {
        for (size_t read_iter = 0; read_iter < 1024 && conn->fd > 0 && conn->state == CONN_READING; read_iter++) {
            handle_read(server, conn);
            if (conn->state != CONN_READING) break;
        }
    }

    if (conn->fd > 0 && (ev & EPOLLOUT)) {
        for (size_t write_iter = 0; write_iter < 1024 && conn->fd > 0 && conn->state == CONN_WRITING; write_iter++) {
            handle_write(server, conn);
            if (conn->state != CONN_WRITING) break;
        }
    }
}

static void accept_pending_connections(HttpServer *server)
{
    CRM_ASSERT(server != NULL);
    for (size_t accept_iter = 0; accept_iter < CRM_MAX_CONNECTIONS; accept_iter++) {
        accept_connection(server);
        if (server->connection_count >= CRM_MAX_CONNECTIONS) break;
    }
}

static CrmError poll_epoll(HttpServer *server, int timeout_ms)
{
    struct epoll_event events[CRM_MAX_EPOLL_EVENTS];
    int ready = epoll_wait(server->epoll_fd, events, CRM_MAX_EPOLL_EVENTS, timeout_ms);

    if (ready < 0) {
        if (errno != EINTR) {
            log_error("epoll_wait failed: %s", strerror(errno));
            return CRM_ERR_IO_FAILED;
        }
        return CRM_OK;
    }

    for (int i = 0; i < ready; i++) {
        int fd = events[i].data.fd;
        uint32_t ev = events[i].events;

        if (fd == server->listen_fd) {
            if (ev & EPOLLIN) accept_pending_connections(server);
            continue;
        }

        Connection *conn = find_connection_by_fd(server, fd);
        if (conn != NULL) {
            handle_epoll_connection_event(server, conn, ev);
        }
    }

    return CRM_OK;
}
#else
static CrmError poll_select(HttpServer *server, int timeout_ms)
{
    fd_set read_fds, write_fds;
    FD_ZERO(&read_fds);
    FD_ZERO(&write_fds);

    int max_fd = server->listen_fd;
    FD_SET(server->listen_fd, &read_fds);

    for (size_t i = 0; i < CRM_MAX_CONNECTIONS; i++) {
        Connection *conn = &server->connections[i];
        if (conn->fd <= 0) continue;
        if (conn->state == CONN_READING) FD_SET(conn->fd, &read_fds);
        else if (conn->state == CONN_WRITING) FD_SET(conn->fd, &write_fds);
        if (conn->fd > max_fd) max_fd = conn->fd;
    }

    struct timeval tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int ready = select(max_fd + 1, &read_fds, &write_fds, NULL, timeout_ms >= 0 ? &tv : NULL);

    if (ready < 0) {
        if (errno != EINTR) {
            log_error("Select failed: %s", strerror(errno));
            return CRM_ERR_IO_FAILED;
        }
        return CRM_OK;
    }

    if (FD_ISSET(server->listen_fd, &read_fds)) accept_connection(server);

    for (size_t i = 0; i < CRM_MAX_CONNECTIONS; i++) {
        Connection *conn = &server->connections[i];
        if (conn->fd <= 0) continue;
        if (FD_ISSET(conn->fd, &read_fds)) handle_read(server, conn);
        if (conn->fd > 0 && FD_ISSET(conn->fd, &write_fds)) handle_write(server, conn);
    }

    return CRM_OK;
}
#endif

CrmError http_server_poll(HttpServer *server, int timeout_ms)
{
    CRM_CHECK_NULL(server);
    CRM_ASSERT(server->listen_fd >= 0);

    check_timeouts(server);

#ifdef __linux__
    return poll_epoll(server, timeout_ms);
#else
    return poll_select(server, timeout_ms);
#endif
}

void http_server_stop(HttpServer *server)
{
    if (server == NULL) {
        return;
    }

    for (size_t i = 0; i < CRM_MAX_CONNECTIONS; i++) {
        if (server->connections[i].fd > 0) {
            close(server->connections[i].fd);
            server->connections[i].fd = 0;
        }
    }

    if (server->listen_fd >= 0) {
        close(server->listen_fd);
        server->listen_fd = -1;
    }

#ifdef __linux__
    if (server->epoll_fd >= 0) {
        close(server->epoll_fd);
        server->epoll_fd = -1;
    }
#endif

    session_store_destroy(server->session_store);
    server->session_store = NULL;

    ratelimit_destroy(server->rate_limiter);
    server->rate_limiter = NULL;

    log_info("Server stopped");
}

#if CRM_THREADING_ENABLED
void http_server_set_work_queue(HttpServer *server, WorkQueue *queue)
{
    CRM_ASSERT(server != NULL);
    server->work_queue = queue;
}

static CrmError handle_session_setup(HttpServer *server,
                                      HttpRequest *req,
                                      HttpResponse *resp)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(server->session_store != NULL);

    const char *session_id_from_cookie = (req->session_id[0] != '\0') ?
                                         req->session_id : NULL;

    Session *session = NULL;
    CrmError err = session_get_or_create(server->session_store,
                                         session_id_from_cookie,
                                         &session);

    if (err != CRM_OK) {
        if (err == CRM_ERR_OVERFLOW) {
            log_warn("Session store full, continuing without session");
        } else {
            log_warn("Failed to get/create session: %s", crm_error_str(err));
        }
        return CRM_OK;
    }

    if (session == NULL) {
        return CRM_OK;
    }

    CRM_ASSERT(session->active);

    int new_session_created = 0;
    if (session_id_from_cookie == NULL ||
        strncmp(session->session_id, req->session_id, 64) != 0) {
        new_session_created = 1;
    }

    if (new_session_created) {
        err = http_response_set_session_cookie(resp, session->session_id);
        if (err != CRM_OK) {
            log_warn("Failed to set session cookie: %s", crm_error_str(err));
        }
        strncpy(req->session_id, session->session_id, sizeof(req->session_id) - 1);
        req->session_id[sizeof(req->session_id) - 1] = '\0';
    }

    return CRM_OK;
}

static CrmError process_single_request(HttpServer *server,
                                        HttpRequest *req,
                                        HttpResponse *resp)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(resp != NULL);

    CrmError err = handle_session_setup(server, req, resp);
    if (err != CRM_OK) {
        return err;
    }

    RouteMatch match;
    err = router_match(&server->router, req->method, req->path, &match);

    if (err == CRM_OK && match.route != NULL) {
        err = match.route->handler(req, resp, match.route->user_data);
        if (err != CRM_OK) {
            log_error("Handler error: %s", crm_error_str(err));
            (void)http_response_error(resp, HTTP_500_INTERNAL_ERROR, NULL, req);
        }
    } else {
        (void)http_response_not_found(resp, req);
    }

    return CRM_OK;
}

static CrmError read_request(int client_fd,
                              char *recv_buf,
                              size_t buf_size,
                              size_t *out_recv_len)
{
    CRM_ASSERT(client_fd >= 0);
    CRM_ASSERT(recv_buf != NULL);
    CRM_ASSERT(out_recv_len != NULL);
    CRM_ASSERT(buf_size > 0);

    size_t recv_len = 0;

    for (int attempt = 0; attempt < 100 && recv_len < buf_size - 1; attempt++) {
        ssize_t n = read(client_fd, recv_buf + recv_len, buf_size - recv_len - 1);
        if (n <= 0) {
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                usleep(1000);
                continue;
            }
            break;
        }
        recv_len += (size_t)n;
        recv_buf[recv_len] = '\0';

        if (recv_len >= 4) {
            const char *end = recv_buf + recv_len - 4;
            if (end[0] == '\r' && end[1] == '\n' && end[2] == '\r' && end[3] == '\n') {
                break;
            }
        }
    }

    if (recv_len == 0) {
        return CRM_ERR_IO_FAILED;
    }

    *out_recv_len = recv_len;
    return CRM_OK;
}

static CrmError send_response(int client_fd,
                               const char *response_buf,
                               size_t response_len)
{
    CRM_ASSERT(client_fd >= 0);
    CRM_ASSERT(response_buf != NULL);

    size_t written = 0;
    for (size_t write_iter = 0; write_iter < 4096 && written < response_len; write_iter++) {
        ssize_t n = write(client_fd, response_buf + written, response_len - written);
        if (n <= 0) {
            if (n < 0) {
                log_warn("Write failed: %s", strerror(errno));
            }
            break;
        }
        written += (size_t)n;
    }

    if (written < response_len) {
        log_warn("Incomplete write: %zu/%zu bytes", written, response_len);
        return CRM_ERR_IO_FAILED;
    }

    return CRM_OK;
}

void http_server_handle_connection(HttpServer *server, int client_fd)
{
    CRM_ASSERT(server != NULL);
    CRM_ASSERT(client_fd >= 0);

    Arena *arena = thread_arena_get();
    if (arena == NULL) {
        log_error("No thread-local arena available");
        close(client_fd);
        return;
    }

    char recv_buf[CRM_MAX_HEADER_SIZE + CRM_MAX_BODY_SIZE];
    size_t recv_len = 0;
    CrmError err = read_request(client_fd, recv_buf, sizeof(recv_buf), &recv_len);
    if (err != CRM_OK) {
        close(client_fd);
        return;
    }

    HttpRequest req;
    err = http_parse_request(recv_buf, recv_len, &req);
    if (err != CRM_OK) {
        log_warn("Failed to parse request");
        close(client_fd);
        return;
    }

    HttpResponse resp;
    err = http_response_init(&resp, arena);
    if (err != CRM_OK) {
        close(client_fd);
        return;
    }
    resp.keep_alive = 0;

    err = process_single_request(server, &req, &resp);
    if (err != CRM_OK) {
        close(client_fd);
        return;
    }

    const char *response_buf;
    size_t response_len;
    err = http_response_build(&resp, &response_buf, &response_len);
    if (err == CRM_OK) {
        (void)send_response(client_fd, response_buf, response_len);
    }

    close(client_fd);
}
#endif

SessionStore *http_server_get_session_store(HttpServer *server)
{
    CRM_ASSERT(server != NULL);
    return server->session_store;
}

CrmError http_server_init_sessions(HttpServer *server, Database *db)
{
    CRM_CHECK_NULL(server);
    CRM_ASSERT(server->session_store != NULL);

    session_store_destroy(server->session_store);

    CrmError err = session_store_create(db, &server->session_store);
    if (err != CRM_OK) {
        log_error("Failed to create session store with database");
        return err;
    }

    if (db != NULL) {
        err = session_store_load_all(server->session_store);
        if (err != CRM_OK) {
            log_warn("Failed to load sessions from database: %d", err);
        }
    }

    return CRM_OK;
}

void http_server_set_rate_limiter(HttpServer *server, RateLimiter *rate_limiter)
{
    CRM_ASSERT(server != NULL);
    server->rate_limiter = rate_limiter;
}
