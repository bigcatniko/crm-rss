#define _DEFAULT_SOURCE

#include "http/http_client.h"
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
#include <netdb.h>
#include <ctype.h>
#include <time.h>

#include <openssl/ssl.h>
#include <openssl/err.h>

#define MAX_READ_ITERATIONS 10000
#define READ_CHUNK_SIZE 4096
#define MAX_CHUNK_SIZE_DIGITS 16

static SSL_CTX *g_client_ssl_ctx = NULL;

/* Helper: Check if IPv4 address is private/reserved */
static bool is_private_ipv4(uint32_t addr)
{
    /* addr is in network byte order */
    uint32_t host = ntohl(addr);

    /* 10.0.0.0/8 */
    if ((host & 0xFF000000) == 0x0A000000) return true;

    /* 172.16.0.0/12 */
    if ((host & 0xFFF00000) == 0xAC100000) return true;

    /* 192.168.0.0/16 */
    if ((host & 0xFFFF0000) == 0xC0A80000) return true;

    /* 127.0.0.0/8 (localhost) */
    if ((host & 0xFF000000) == 0x7F000000) return true;

    /* 169.254.0.0/16 (link-local) */
    if ((host & 0xFFFF0000) == 0xA9FE0000) return true;

    /* 0.0.0.0/8 */
    if ((host & 0xFF000000) == 0x00000000) return true;

    /* 224.0.0.0/4 (multicast) */
    if ((host & 0xF0000000) == 0xE0000000) return true;

    /* 240.0.0.0/4 (reserved) */
    if ((host & 0xF0000000) == 0xF0000000) return true;

    return false;
}

static CrmError parse_url(const char * restrict url,
                          char * restrict host, size_t host_size,
                          int * restrict port,
                          char * restrict path, size_t path_size,
                          bool * restrict use_ssl)
{
    CRM_ASSERT(url != NULL);
    CRM_ASSERT(host != NULL && host_size > 0);
    CRM_ASSERT(port != NULL);
    CRM_ASSERT(path != NULL && path_size > 0);
    CRM_ASSERT(use_ssl != NULL);

    const char *start = NULL;
    int default_port = 80;

    if (strncmp(url, "https://", 8) == 0) {
        start = url + 8;
        default_port = 443;
        *use_ssl = true;
    } else if (strncmp(url, "http://", 7) == 0) {
        start = url + 7;
        default_port = 80;
        *use_ssl = false;
    } else {
        log_warn("URL must start with http:// or https:// (got: %.20s)", url);
        return CRM_ERR_INVALID_ARG;
    }

    const char *slash = strchr(start, '/');
    const char *colon = strchr(start, ':');

    const char *host_end = slash ? slash : (start + strlen(start));
    if (colon && colon < host_end) {
        host_end = colon;
    }

    size_t host_len = (size_t)(host_end - start);
    if (host_len == 0 || host_len >= host_size) {
        log_warn("Invalid host in URL");
        return CRM_ERR_INVALID_ARG;
    }

    memcpy(host, start, host_len);
    host[host_len] = '\0';

    *port = default_port;
    if (colon && colon < (slash ? slash : (start + strlen(start)))) {
        const char *port_str = colon + 1;
        long port_val = strtol(port_str, NULL, 10);
        if (port_val <= 0 || port_val > 65535) {
            log_warn("Invalid port in URL");
            return CRM_ERR_INVALID_ARG;
        }
        *port = (int)port_val;
    }

    if (slash) {
        size_t path_len = strlen(slash);
        if (path_len >= path_size) {
            log_warn("Path too long in URL");
            return CRM_ERR_INVALID_ARG;
        }
        strncpy(path, slash, path_size - 1);
        path[path_size - 1] = '\0';
    } else {
        strncpy(path, "/", path_size - 1);
        path[path_size - 1] = '\0';
    }

    return CRM_OK;
}

/*
 * Connect with timeout using select().
 * NASA Rule 4: <60 lines.
 */
static CrmError connect_with_timeout(int sockfd,
                                      const struct sockaddr *addr,
                                      socklen_t addrlen,
                                      int timeout_ms)
{
    CRM_ASSERT(sockfd >= 0);
    CRM_ASSERT(addr != NULL);
    CRM_ASSERT(timeout_ms > 0);

    /* Set non-blocking */
    int flags = fcntl(sockfd, F_GETFL, 0);
    if (flags < 0) {
        return CRM_ERR_IO_FAILED;
    }
    if (fcntl(sockfd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return CRM_ERR_IO_FAILED;
    }

    /* Initiate connection */
    int ret = connect(sockfd, addr, addrlen);
    if (ret == 0) {
        /* Connected immediately - restore blocking mode */
        if (fcntl(sockfd, F_SETFL, flags) < 0) {
            return CRM_ERR_IO_FAILED;
        }
        return CRM_OK;
    }

    if (errno != EINPROGRESS) {
        return CRM_ERR_IO_FAILED;
    }

    /* Wait for connection with timeout */
    fd_set write_fds;
    FD_ZERO(&write_fds);
    FD_SET(sockfd, &write_fds);

    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    ret = select(sockfd + 1, NULL, &write_fds, NULL, &tv);
    if (ret <= 0) {
        return (ret == 0) ? CRM_ERR_TIMEOUT : CRM_ERR_IO_FAILED;
    }

    /* Check if connection succeeded */
    int sock_err = 0;
    socklen_t len = sizeof(sock_err);
    if (getsockopt(sockfd, SOL_SOCKET, SO_ERROR, &sock_err, &len) < 0) {
        return CRM_ERR_IO_FAILED;
    }

    if (sock_err != 0) {
        errno = sock_err;
        return CRM_ERR_IO_FAILED;
    }

    /* Restore blocking mode */
    if (fcntl(sockfd, F_SETFL, flags) < 0) {
        return CRM_ERR_IO_FAILED;
    }

    return CRM_OK;
}

static ssize_t read_with_timeout(int sockfd, void *buf, size_t count, int timeout_ms)
{
    CRM_ASSERT(sockfd >= 0);
    CRM_ASSERT(buf != NULL);

    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(sockfd, &read_fds);

    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int ret = select(sockfd + 1, &read_fds, NULL, NULL, &tv);
    if (ret < 0) {
        return -1;
    }
    if (ret == 0) {
        errno = ETIMEDOUT;
        return -1;
    }

    return read(sockfd, buf, count);
}

static ssize_t read_socket_or_ssl(SSL *ssl, int sockfd,
                                   void *buf, size_t count, int timeout_ms)
{
    CRM_ASSERT(buf != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    if (ssl != NULL) {
        int n = SSL_read(ssl, buf, (int)count);
        if (n <= 0) {
            errno = EIO;
            return -1;
        }
        return (ssize_t)n;
    }

    return read_with_timeout(sockfd, buf, count, timeout_ms);
}

static ssize_t write_socket_or_ssl(SSL *ssl, int sockfd,
                                    const void *buf, size_t count)
{
    CRM_ASSERT(buf != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    if (ssl != NULL) {
        int n = SSL_write(ssl, buf, (int)count);
        if (n <= 0) {
            return -1;
        }
        return (ssize_t)n;
    }

    return write(sockfd, buf, count);
}

/*
 * Parse HTTP status line.
 * NASA Rule 4: <60 lines.
 */
static CrmError parse_status_line(const char * restrict line, int * restrict status_code)
{
    CRM_ASSERT(line != NULL);
    CRM_ASSERT(status_code != NULL);

    /* Expected format: "HTTP/1.x NNN ..." */
    if (strncmp(line, "HTTP/", 5) != 0) {
        log_warn("Invalid HTTP response (missing HTTP/)");
        return CRM_ERR_PARSE_FAILED;
    }

    /* Find first space */
    const char *space = strchr(line, ' ');
    if (!space) {
        log_warn("Invalid HTTP status line");
        return CRM_ERR_PARSE_FAILED;
    }

    /* Parse status code */
    long code = strtol(space + 1, NULL, 10);
    if (code < 100 || code > 599) {
        log_warn("Invalid HTTP status code: %ld", code);
        return CRM_ERR_PARSE_FAILED;
    }

    *status_code = (int)code;
    return CRM_OK;
}

/*
 * Find header value (case-insensitive).
 * NASA Rule 4: <60 lines.
 */
static const char *find_header(const char * restrict headers,
                               const char * restrict name)
{
    CRM_ASSERT(headers != NULL);
    CRM_ASSERT(name != NULL);

    size_t name_len = strlen(name);
    const char *line = headers;

    /* NASA Rule 2: Bounded search - max 100 headers */
    for (int i = 0; i < 100 && *line; i++) {
        /* Check if line starts with header name (case-insensitive) */
        if (strncasecmp(line, name, name_len) == 0 && line[name_len] == ':') {
            /* Skip ": " and whitespace */
            const char *value = line + name_len + 1;
            while (*value == ' ' || *value == '\t') {
                value++;
            }
            return value;
        }

        /* Move to next line */
        line = strstr(line, "\r\n");
        if (!line) break;
        line += 2;
        if (*line == '\r') break;  /* End of headers */
    }

    return NULL;
}

static CrmError read_headers_buffer(SSL *ssl, int sockfd,
                                     char *headers, size_t *headers_len,
                                     char **body_start, size_t *body_start_len)
{
    CRM_ASSERT(headers != NULL);
    CRM_ASSERT(headers_len != NULL);
    CRM_ASSERT(body_start != NULL);
    CRM_ASSERT(body_start_len != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    *headers_len = 0;
    *body_start = NULL;
    *body_start_len = 0;
    bool found_end = false;

    for (int i = 0; i < 1000 && *headers_len < HTTP_CLIENT_MAX_HEADER_SIZE - 1; i++) {
        ssize_t n = read_socket_or_ssl(ssl, sockfd, headers + *headers_len,
                                        HTTP_CLIENT_MAX_HEADER_SIZE - *headers_len - 1,
                                        HTTP_CLIENT_TIMEOUT_MS);
        if (n <= 0) {
            return (errno == ETIMEDOUT) ? CRM_ERR_TIMEOUT : CRM_ERR_IO_FAILED;
        }

        *headers_len += (size_t)n;
        headers[*headers_len] = '\0';

        char *end_marker = strstr(headers, "\r\n\r\n");
        if (end_marker) {
            *body_start = end_marker + 4;
            *body_start_len = *headers_len - (size_t)(*body_start - headers);
            *headers_len = (size_t)(end_marker - headers) + 4;
            found_end = true;
            break;
        }
    }

    if (!found_end) {
        log_warn("Headers too large or incomplete");
        return CRM_ERR_OVERFLOW;
    }

    return CRM_OK;
}

/* Helper: Parse Content-Length header */
static CrmError parse_content_length(const char *headers, size_t *content_length)
{
    CRM_ASSERT(headers != NULL);
    CRM_ASSERT(content_length != NULL);

    *content_length = 0;
    const char *cl = find_header(headers, "Content-Length");
    if (cl) {
        long len = strtol(cl, NULL, 10);
        if (len < 0 || len > HTTP_CLIENT_MAX_RESPONSE_SIZE) {
            log_warn("Invalid Content-Length: %ld", len);
            return CRM_ERR_OVERFLOW;
        }
        *content_length = (size_t)len;
    }

    return CRM_OK;
}

/* Helper: Extract Location header for redirects */
static void extract_location(const char *headers, Arena *arena, char **location)
{
    CRM_ASSERT(headers != NULL);
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(location != NULL);

    *location = NULL;
    const char *loc = find_header(headers, "Location");
    if (loc) {
        const char *loc_end = strstr(loc, "\r\n");
        if (loc_end) {
            size_t loc_len = (size_t)(loc_end - loc);
            if (loc_len > 0 && loc_len < HTTP_CLIENT_MAX_URL_LENGTH) {
                char *loc_copy = arena_alloc(arena, loc_len + 1, 1);
                if (loc_copy) {
                    memcpy(loc_copy, loc, loc_len);
                    loc_copy[loc_len] = '\0';
                    *location = loc_copy;
                }
            }
        }
    }
}

static CrmError read_response_headers(SSL *ssl, int sockfd,
                                       Arena * restrict arena,
                                       int * restrict status_code,
                                       char ** restrict headers_out,
                                       size_t * restrict content_length,
                                       bool * restrict chunked,
                                       char ** restrict location,
                                       char ** restrict body_start,
                                       size_t * restrict body_start_len)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(status_code != NULL);
    CRM_ASSERT(headers_out != NULL);
    CRM_ASSERT(content_length != NULL);
    CRM_ASSERT(chunked != NULL);
    CRM_ASSERT(location != NULL);
    CRM_ASSERT(body_start != NULL);
    CRM_ASSERT(body_start_len != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    char *headers = arena_alloc(arena, HTTP_CLIENT_MAX_HEADER_SIZE, 1);
    if (!headers) {
        return CRM_ERR_ALLOC_FAILED;
    }

    size_t headers_len = 0;
    CRM_CHECK(read_headers_buffer(ssl, sockfd, headers, &headers_len,
                                   body_start, body_start_len));

    CRM_CHECK(parse_status_line(headers, status_code));

    *chunked = false;
    const char *te = find_header(headers, "Transfer-Encoding");
    if (te && strstr(te, "chunked")) {
        *chunked = true;
        *content_length = 0;
    } else {
        CRM_CHECK(parse_content_length(headers, content_length));
    }

    extract_location(headers, arena, location);

    *headers_out = headers;
    return CRM_OK;
}

static CrmError read_exact(SSL *ssl, int sockfd, char *buf, size_t len)
{
    CRM_ASSERT(buf != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    size_t total = 0;

    for (int i = 0; i < MAX_READ_ITERATIONS && total < len; i++) {
        ssize_t n = read_socket_or_ssl(ssl, sockfd, buf + total, len - total,
                                        HTTP_CLIENT_TIMEOUT_MS);
        if (n < 0) {
            return (errno == ETIMEDOUT) ? CRM_ERR_TIMEOUT : CRM_ERR_IO_FAILED;
        }
        if (n == 0) {
            log_warn("Connection closed before reading %zu bytes", len - total);
            return CRM_ERR_IO_FAILED;
        }
        total += (size_t)n;
    }

    if (total < len) {
        return CRM_ERR_TIMEOUT;
    }

    return CRM_OK;
}

static CrmError read_line(SSL *ssl, int sockfd,
                           char *buf, size_t buf_size, size_t *out_len)
{
    CRM_ASSERT(buf != NULL && buf_size > 0);
    CRM_ASSERT(out_len != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    size_t pos = 0;

    for (int i = 0; i < 10000 && pos < buf_size - 1; i++) {
        char c;
        ssize_t n = read_socket_or_ssl(ssl, sockfd, &c, 1, HTTP_CLIENT_TIMEOUT_MS);
        if (n <= 0) {
            return (errno == ETIMEDOUT) ? CRM_ERR_TIMEOUT : CRM_ERR_IO_FAILED;
        }

        buf[pos++] = c;

        if (pos >= 2 && buf[pos - 2] == '\r' && buf[pos - 1] == '\n') {
            buf[pos] = '\0';
            *out_len = pos;
            return CRM_OK;
        }
    }

    return CRM_ERR_OVERFLOW;
}

static CrmError read_chunked_body(SSL *ssl, int sockfd,
                                   Arena * restrict arena,
                                   char * restrict buffered_data,
                                   size_t buffered_len,
                                   char ** restrict body_out,
                                   size_t * restrict body_len)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(body_out != NULL);
    CRM_ASSERT(body_len != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    char *body = arena_alloc(arena, HTTP_CLIENT_MAX_RESPONSE_SIZE, 1);
    if (!body) {
        return CRM_ERR_ALLOC_FAILED;
    }

    size_t total = 0;

    (void)buffered_data;
    (void)buffered_len;

    for (int chunk_count = 0; chunk_count < 1000; chunk_count++) {
        char chunk_size_line[MAX_CHUNK_SIZE_DIGITS + 4];
        size_t line_len = 0;
        CRM_CHECK(read_line(ssl, sockfd, chunk_size_line,
                           sizeof(chunk_size_line), &line_len));

        long chunk_size = strtol(chunk_size_line, NULL, 16);
        if (chunk_size < 0 || chunk_size > HTTP_CLIENT_MAX_RESPONSE_SIZE) {
            log_warn("Invalid chunk size: %ld", chunk_size);
            return CRM_ERR_PARSE_FAILED;
        }

        if (chunk_size == 0) {
            break;
        }

        if (total + (size_t)chunk_size > HTTP_CLIENT_MAX_RESPONSE_SIZE) {
            log_warn("Chunked response exceeds size limit");
            return CRM_ERR_OVERFLOW;
        }

        CRM_CHECK(read_exact(ssl, sockfd, body + total, (size_t)chunk_size));
        total += (size_t)chunk_size;

        char crlf[2];
        CRM_CHECK(read_exact(ssl, sockfd, crlf, 2));
    }

    body[total] = '\0';
    *body_out = body;
    *body_len = total;

    return CRM_OK;
}

static CrmError read_body_with_length(SSL *ssl, int sockfd,
                                       Arena * restrict arena,
                                       size_t content_length,
                                       char * restrict buffered_data,
                                       size_t buffered_len,
                                       char ** restrict body_out,
                                       size_t * restrict body_len)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(body_out != NULL);
    CRM_ASSERT(body_len != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    if (content_length > HTTP_CLIENT_MAX_RESPONSE_SIZE) {
        log_warn("Content-Length exceeds limit: %zu", content_length);
        return CRM_ERR_OVERFLOW;
    }

    char *body = arena_alloc(arena, content_length + 1, 1);
    if (!body) {
        return CRM_ERR_ALLOC_FAILED;
    }

    size_t already_read = 0;
    if (buffered_data && buffered_len > 0) {
        already_read = (buffered_len < content_length) ? buffered_len : content_length;
        memcpy(body, buffered_data, already_read);
    }

    if (already_read < content_length) {
        CRM_CHECK(read_exact(ssl, sockfd, body + already_read,
                            content_length - already_read));
    }

    body[content_length] = '\0';
    *body_out = body;
    *body_len = content_length;

    return CRM_OK;
}

static CrmError read_response_body(SSL *ssl, int sockfd,
                                    Arena * restrict arena,
                                    size_t content_length, bool chunked,
                                    char * restrict buffered_data,
                                    size_t buffered_len,
                                    char ** restrict body_out,
                                    size_t * restrict body_len)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(body_out != NULL);
    CRM_ASSERT(body_len != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    if (chunked) {
        return read_chunked_body(ssl, sockfd, arena, buffered_data, buffered_len,
                                body_out, body_len);
    }

    if (content_length > 0) {
        return read_body_with_length(ssl, sockfd, arena, content_length,
                                      buffered_data, buffered_len,
                                      body_out, body_len);
    }

    char *body = arena_alloc(arena, HTTP_CLIENT_MAX_RESPONSE_SIZE, 1);
    if (!body) {
        return CRM_ERR_ALLOC_FAILED;
    }

    size_t total = 0;

    if (buffered_data && buffered_len > 0) {
        if (buffered_len > HTTP_CLIENT_MAX_RESPONSE_SIZE) {
            return CRM_ERR_OVERFLOW;
        }
        memcpy(body, buffered_data, buffered_len);
        total = buffered_len;
    }

    for (int i = 0; i < MAX_READ_ITERATIONS && total < HTTP_CLIENT_MAX_RESPONSE_SIZE - 1; i++) {
        ssize_t n = read_socket_or_ssl(ssl, sockfd, body + total,
                                        READ_CHUNK_SIZE,
                                        HTTP_CLIENT_TIMEOUT_MS);
        if (n < 0) {
            if (errno == ETIMEDOUT) break;
            return CRM_ERR_IO_FAILED;
        }
        if (n == 0) break;

        total += (size_t)n;
    }

    body[total] = '\0';
    *body_out = body;
    *body_len = total;

    return CRM_OK;
}

/*
 * Resolve DNS with SSRF protection.
 * NASA Rule 4: <60 lines.
 * Returns: addrinfo* on success (caller must free), NULL on error.
 */
static CrmError http_client_resolve_dns(const char * restrict host,
                                         int port,
                                         struct addrinfo ** restrict res_out)
{
    CRM_ASSERT(host != NULL);
    CRM_ASSERT(port > 0 && port <= 65535);
    CRM_ASSERT(res_out != NULL);

    /* Setup hints for IPv4 TCP */
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;  /* IPv4 only */
    hints.ai_socktype = SOCK_STREAM;

    /* Convert port to string */
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", port);

    /* Resolve hostname */
    struct addrinfo *res = NULL;
    int gai_err = getaddrinfo(host, port_str, &hints, &res);
    if (gai_err != 0) {
        log_warn("DNS resolution failed for %s: %s", host, gai_strerror(gai_err));
        return CRM_ERR_IO_FAILED;
    }

    /* SSRF protection: Check if resolved IP is private */
    struct sockaddr_in *addr_in = (struct sockaddr_in *)res->ai_addr;
    if (is_private_ipv4(addr_in->sin_addr.s_addr)) {
        log_warn("SSRF blocked: %s resolves to private IP", host);
        freeaddrinfo(res);
        return CRM_ERR_INVALID_ARG;
    }

    *res_out = res;
    return CRM_OK;
}

/*
 * Create socket and connect with timeout.
 * NASA Rule 4: <60 lines.
 */
static CrmError http_client_connect(const struct addrinfo * restrict addr_info,
                                     const char * restrict host,
                                     int port,
                                     int * restrict sockfd_out)
{
    CRM_ASSERT(addr_info != NULL);
    CRM_ASSERT(host != NULL);
    CRM_ASSERT(port > 0 && port <= 65535);
    CRM_ASSERT(sockfd_out != NULL);

    /* Create socket */
    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        log_warn("Failed to create socket: %s", strerror(errno));
        return CRM_ERR_IO_FAILED;
    }

    /* Connect with timeout */
    CrmError err = connect_with_timeout(sockfd, addr_info->ai_addr,
                                        addr_info->ai_addrlen,
                                        HTTP_CLIENT_TIMEOUT_MS);
    if (err != CRM_OK) {
        log_warn("Connection failed to %s:%d", host, port);
        close(sockfd);
        return err;
    }

    *sockfd_out = sockfd;
    return CRM_OK;
}

static CrmError http_client_send_request(SSL *ssl, int sockfd,
                                          const char * restrict host,
                                          const char * restrict path)
{
    CRM_ASSERT(host != NULL);
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    char request[4096];
    int req_len = snprintf(request, sizeof(request),
                          "GET %s HTTP/1.1\r\n"
                          "Host: %s\r\n"
                          "User-Agent: LifeCRM/1.0\r\n"
                          "Accept: */*\r\n"
                          "Connection: close\r\n"
                          "\r\n",
                          path, host);

    if (req_len < 0 || req_len >= (int)sizeof(request)) {
        return CRM_ERR_OVERFLOW;
    }

    ssize_t sent = write_socket_or_ssl(ssl, sockfd, request, (size_t)req_len);
    if (sent != req_len) {
        log_warn("Failed to send HTTP request");
        return CRM_ERR_IO_FAILED;
    }

    return CRM_OK;
}

static CrmError http_client_read_response(SSL *ssl, int sockfd,
                                           Arena * restrict arena,
                                           HttpClientResponse * restrict response)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(response != NULL);
    CRM_ASSERT(sockfd >= 0 || ssl != NULL);

    char *headers = NULL;
    size_t content_length = 0;
    bool chunked = false;
    char *location = NULL;
    char *body_start = NULL;
    size_t body_start_len = 0;

    CrmError err = read_response_headers(ssl, sockfd, arena,
                                          &response->status_code,
                                          &headers, &content_length, &chunked,
                                          &location, &body_start, &body_start_len);
    if (err != CRM_OK) {
        return err;
    }

    response->content_type = NULL;
    const char *ct = find_header(headers, "Content-Type");
    if (ct) {
        const char *ct_end = strstr(ct, "\r\n");
        if (ct_end) {
            size_t ct_len = (size_t)(ct_end - ct);
            char *ct_copy = arena_alloc(arena, ct_len + 1, 1);
            if (ct_copy) {
                memcpy(ct_copy, ct, ct_len);
                ct_copy[ct_len] = '\0';
                response->content_type = ct_copy;
            }
        }
    }

    if (response->status_code >= 300 && response->status_code < 400 && location) {
        response->body = location;
        response->body_len = strlen(location);
        return CRM_OK;
    }

    return read_response_body(ssl, sockfd, arena, content_length, chunked,
                             body_start, body_start_len,
                             (char **)&response->body, &response->body_len);
}

static CrmError http_get_once(Arena * restrict arena,
                               const char * restrict host,
                               int port,
                               const char * restrict path,
                               bool use_ssl,
                               HttpClientResponse * restrict response)
{
    CRM_ASSERT(arena != NULL);
    CRM_ASSERT(host != NULL);
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(response != NULL);
    CRM_ASSERT(port > 0 && port <= 65535);

    struct addrinfo *res = NULL;
    CrmError err = http_client_resolve_dns(host, port, &res);
    if (err != CRM_OK) {
        return err;
    }

    int sockfd = -1;
    err = http_client_connect(res, host, port, &sockfd);
    freeaddrinfo(res);
    if (err != CRM_OK) {
        return err;
    }

    SSL *ssl = NULL;
    if (use_ssl) {
        if (g_client_ssl_ctx == NULL) {
            SSL_library_init();
            SSL_load_error_strings();
            g_client_ssl_ctx = SSL_CTX_new(TLS_client_method());
            if (g_client_ssl_ctx == NULL) {
                close(sockfd);
                return CRM_ERR_NETWORK;
            }
        }

        ssl = SSL_new(g_client_ssl_ctx);
        if (ssl == NULL) {
            close(sockfd);
            return CRM_ERR_ALLOC_FAILED;
        }

        if (SSL_set_fd(ssl, sockfd) != 1) {
            SSL_free(ssl);
            close(sockfd);
            return CRM_ERR_NETWORK;
        }

        if (SSL_connect(ssl) != 1) {
            SSL_free(ssl);
            close(sockfd);
            return CRM_ERR_NETWORK;
        }
    }

    err = http_client_send_request(ssl, sockfd, host, path);
    if (err != CRM_OK) {
        if (ssl) SSL_free(ssl);
        close(sockfd);
        return err;
    }

    err = http_client_read_response(ssl, sockfd, arena, response);
    if (ssl) SSL_free(ssl);
    close(sockfd);

    return err;
}

static CrmError http_handle_redirect(const HttpClientResponse *response,
                                     char *current_url, size_t url_buf_size)
{
    CRM_ASSERT(response != NULL);
    CRM_ASSERT(current_url != NULL);

    if (response->body == NULL || response->body_len == 0) {
        log_warn("Redirect without Location header");
        return CRM_ERR_PARSE_FAILED;
    }

    if (response->body_len >= url_buf_size) {
        log_warn("Redirect URL too long");
        return CRM_ERR_OVERFLOW;
    }

    if (!http_client_url_is_safe(response->body)) {
        log_warn("SSRF blocked: Redirect to unsafe URL: %s", response->body);
        return CRM_ERR_INVALID_ARG;
    }

    strncpy(current_url, response->body, url_buf_size - 1);
    current_url[url_buf_size - 1] = '\0';
    return CRM_OK;
}

CrmError http_client_get(Arena *arena, const char *url, HttpClientResponse *response)
{
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(url);
    CRM_CHECK_NULL(response);

    size_t url_len = strlen(url);
    if (url_len == 0 || url_len >= HTTP_CLIENT_MAX_URL_LENGTH) {
        log_warn("URL too long or empty");
        return CRM_ERR_INVALID_ARG;
    }

    memset(response, 0, sizeof(HttpClientResponse));

    char current_url[HTTP_CLIENT_MAX_URL_LENGTH];
    strncpy(current_url, url, sizeof(current_url) - 1);
    current_url[sizeof(current_url) - 1] = '\0';

    for (int redirect_count = 0; redirect_count < HTTP_CLIENT_MAX_REDIRECTS; redirect_count++) {
        char host[HTTP_CLIENT_MAX_HOST_LENGTH];
        int port = 80;
        char path[HTTP_CLIENT_MAX_PATH_LENGTH];
        bool use_ssl = false;

        CRM_CHECK(parse_url(current_url, host, sizeof(host), &port,
                           path, sizeof(path), &use_ssl));

        log_info("HTTP%s GET %s (attempt %d)", use_ssl ? "S" : "",
                 current_url, redirect_count + 1);

        CrmError err = http_get_once(arena, host, port, path, use_ssl, response);
        if (err != CRM_OK) {
            return err;
        }

        if (response->status_code >= 300 && response->status_code < 400) {
            CRM_CHECK(http_handle_redirect(response, current_url, sizeof(current_url)));

            memset(response, 0, sizeof(HttpClientResponse));
            continue;
        }

        return CRM_OK;
    }

    log_warn("Too many redirects (>%d)", HTTP_CLIENT_MAX_REDIRECTS);
    return CRM_ERR_OVERFLOW;
}

bool http_client_url_is_safe(const char *url)
{
    if (url == NULL) {
        return false;
    }

    char host[HTTP_CLIENT_MAX_HOST_LENGTH];
    int port = 80;
    char path[HTTP_CLIENT_MAX_PATH_LENGTH];
    bool use_ssl = false;

    if (parse_url(url, host, sizeof(host), &port, path, sizeof(path), &use_ssl) != CRM_OK) {
        return false;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo *res = NULL;
    int gai_err = getaddrinfo(host, port_str, &hints, &res);
    if (gai_err != 0) {
        return false;
    }

    bool safe = true;
    for (struct addrinfo *p = res; p != NULL; p = p->ai_next) {
        if (p->ai_family == AF_INET) {
            struct sockaddr_in *addr = (struct sockaddr_in *)p->ai_addr;
            if (is_private_ipv4(addr->sin_addr.s_addr)) {
                safe = false;
                break;
            }
        }
    }

    freeaddrinfo(res);
    return safe;
}
