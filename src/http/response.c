/*
 * LifeCRM - HTTP Response Builder Implementation
 *
 * NASA Rule 5: Assertions on buffer operations.
 * NASA Rule 7: All allocations checked.
 */

#include "http/response.h"
#include "config.h"

#include <string.h>
#include <stdio.h>
#include <stdarg.h>
#include <time.h>

/* Initial buffer sizes */
#define INITIAL_HEADERS_SIZE 1024
#define INITIAL_BODY_SIZE 4096

/* Forward declaration for security headers */
static CrmError add_security_headers(HttpResponse *resp);

CrmError http_response_init(HttpResponse *resp, Arena *arena)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(arena);

    memset(resp, 0, sizeof(HttpResponse));

    resp->arena = arena;
    resp->status = HTTP_200_OK;
    resp->file_fd = -1;  /* No file-based response by default */

    /* Allocate header buffer */
    resp->headers_buf = arena_alloc(arena, INITIAL_HEADERS_SIZE, 1);
    if (resp->headers_buf == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }
    resp->headers_cap = INITIAL_HEADERS_SIZE;
    resp->headers_len = 0;
    resp->headers_buf[0] = '\0';

    /* Allocate body buffer */
    resp->body_buf = arena_alloc(arena, INITIAL_BODY_SIZE, 1);
    if (resp->body_buf == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }
    resp->body_cap = INITIAL_BODY_SIZE;
    resp->body_len = 0;
    resp->body_buf[0] = '\0';

    /* Add standard security headers to all responses */
    CRM_CHECK(add_security_headers(resp));

    CRM_ASSERT(resp->arena != NULL);
    CRM_ASSERT(resp->headers_buf != NULL);
    return CRM_OK;
}

CrmError http_response_set_status(HttpResponse *resp, HttpStatus status)
{
    CRM_CHECK_NULL(resp);
    resp->status = status;
    return CRM_OK;
}

const char *http_status_text(HttpStatus status)
{
    switch (status) {
        case HTTP_200_OK:              return "OK";
        case HTTP_201_CREATED:         return "Created";
        case HTTP_204_NO_CONTENT:      return "No Content";
        case HTTP_301_MOVED:           return "Moved Permanently";
        case HTTP_302_FOUND:           return "Found";
        case HTTP_304_NOT_MODIFIED:    return "Not Modified";
        case HTTP_400_BAD_REQUEST:     return "Bad Request";
        case HTTP_401_UNAUTHORIZED:    return "Unauthorized";
        case HTTP_403_FORBIDDEN:       return "Forbidden";
        case HTTP_404_NOT_FOUND:       return "Not Found";
        case HTTP_405_METHOD_NOT_ALLOWED: return "Method Not Allowed";
        case HTTP_413_TOO_LARGE:       return "Payload Too Large";
        case HTTP_429_TOO_MANY_REQUESTS: return "Too Many Requests";
        case HTTP_500_INTERNAL_ERROR:  return "Internal Server Error";
        case HTTP_503_UNAVAILABLE:     return "Service Unavailable";
        default:                       return "Unknown";
    }
}

/* Ensure buffer has capacity */
static CrmError ensure_body_capacity(HttpResponse *resp, size_t needed)
{
    CRM_ASSERT(resp != NULL);

    if (resp->body_len + needed <= resp->body_cap) {
        return CRM_OK;
    }

    /* Grow buffer - NASA Rule 2: bounded by log2(max) iterations */
    size_t new_cap = resp->body_cap * 2;
    for (int grow = 0; grow < 32 && new_cap < resp->body_len + needed; grow++) {
        new_cap *= 2;
    }

    /* Limit maximum size */
    if (new_cap > CRM_MAX_BODY_SIZE) {
        return CRM_ERR_OVERFLOW;
    }

    char *new_buf = arena_alloc(resp->arena, new_cap, 1);
    if (new_buf == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    memcpy(new_buf, resp->body_buf, resp->body_len);
    resp->body_buf = new_buf;
    resp->body_cap = new_cap;

    return CRM_OK;
}

CrmError http_response_add_header(HttpResponse *resp, const char *name, const char *value)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(name);
    CRM_CHECK_NULL(value);

    /* Format: "Name: Value\r\n" */
    size_t name_len = strlen(name);
    size_t value_len = strlen(value);
    size_t needed = name_len + 2 + value_len + 2; /* ": " + "\r\n" */

    if (resp->headers_len + needed >= resp->headers_cap) {
        return CRM_ERR_OVERFLOW;
    }

    int written = snprintf(resp->headers_buf + resp->headers_len,
                           resp->headers_cap - resp->headers_len,
                           "%s: %s\r\n", name, value);

    if (written < 0 || (size_t)written >= resp->headers_cap - resp->headers_len) {
        return CRM_ERR_OVERFLOW;
    }

    resp->headers_len += (size_t)written;

    CRM_ASSERT(resp->headers_len < resp->headers_cap);
    return CRM_OK;
}

CrmError http_response_set_content_type(HttpResponse *resp, const char *content_type)
{
    return http_response_add_header(resp, "Content-Type", content_type);
}

CrmError http_response_write(HttpResponse *resp, const char *data, size_t len)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(data);

    if (len == 0) {
        return CRM_OK;
    }

    CRM_CHECK(ensure_body_capacity(resp, len + 1));

    memcpy(resp->body_buf + resp->body_len, data, len);
    resp->body_len += len;
    resp->body_buf[resp->body_len] = '\0';

    return CRM_OK;
}

CrmError http_response_write_str(HttpResponse *resp, const char *str)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(str);

    return http_response_write(resp, str, strlen(str));
}

CrmError http_response_writef(HttpResponse *resp, const char *fmt, ...)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(fmt);

    va_list args;
    va_start(args, fmt);

    /* First pass: determine length */
    va_list args_copy;
    va_copy(args_copy, args);
    int len = vsnprintf(NULL, 0, fmt, args_copy);
    va_end(args_copy);

    if (len < 0) {
        va_end(args);
        return CRM_ERR_INTERNAL;
    }

    /* Ensure capacity */
    CrmError err = ensure_body_capacity(resp, (size_t)len + 1);
    if (err != CRM_OK) {
        va_end(args);
        return err;
    }

    /* Write */
    int written = vsnprintf(resp->body_buf + resp->body_len,
                            resp->body_cap - resp->body_len,
                            fmt, args);
    va_end(args);

    if (written < 0) {
        return CRM_ERR_INTERNAL;
    }

    resp->body_len += (size_t)written;

    CRM_ASSERT(resp->body_len < resp->body_cap);
    return CRM_OK;
}

/* Helper: Add Connection and Keep-Alive headers */
static CrmError add_connection_headers(HttpResponse *resp)
{
    CRM_ASSERT(resp != NULL);

    if (resp->keep_alive) {
        CRM_CHECK(http_response_add_header(resp, "Connection", "keep-alive"));
        char ka_value[64];
        int ka_len = snprintf(ka_value, sizeof(ka_value),
                             "timeout=%d, max=%d",
                             CRM_KEEPALIVE_TIMEOUT, CRM_KEEPALIVE_MAX_REQUESTS);
        if (ka_len > 0 && (size_t)ka_len < sizeof(ka_value)) {
            CRM_CHECK(http_response_add_header(resp, "Keep-Alive", ka_value));
        }
    } else {
        CRM_CHECK(http_response_add_header(resp, "Connection", "close"));
    }

    return CRM_OK;
}

/* Helper: Build status line into buffer */
static CrmError build_status_line(HttpResponse *resp, char *status_line, size_t buf_size, int *out_len)
{
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(status_line != NULL);
    CRM_ASSERT(out_len != NULL);

    const char *status_text = http_status_text(resp->status);
    int status_len = snprintf(status_line, buf_size,
                              "HTTP/1.1 %d %s\r\n", resp->status, status_text);

    if (status_len < 0) {
        return CRM_ERR_INTERNAL;
    }

    *out_len = status_len;
    return CRM_OK;
}

/* Helper: Assemble response into output buffer */
static void assemble_response(HttpResponse *resp, char *buffer,
                              const char *status_line, int status_len,
                              const char *content_len_header, int cl_len)
{
    CRM_ASSERT(resp != NULL);
    CRM_ASSERT(buffer != NULL);

    char *p = buffer;

    memcpy(p, status_line, (size_t)status_len);
    p += status_len;

    memcpy(p, resp->headers_buf, resp->headers_len);
    p += resp->headers_len;

    memcpy(p, content_len_header, (size_t)cl_len);
    p += cl_len;

    memcpy(p, "\r\n", 2);
    p += 2;

    if (resp->body_len > 0) {
        memcpy(p, resp->body_buf, resp->body_len);
        p += resp->body_len;
    }

    *p = '\0';
}

CrmError http_response_build(HttpResponse *resp, const char **out_buffer, size_t *out_len)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(out_buffer);
    CRM_CHECK_NULL(out_len);

    CRM_CHECK(add_connection_headers(resp));

    char status_line[64];
    int status_len;
    CRM_CHECK(build_status_line(resp, status_line, sizeof(status_line), &status_len));

    char content_len_header[64];
    int cl_len = snprintf(content_len_header, sizeof(content_len_header),
                          "Content-Length: %zu\r\n", resp->body_len);

    if (cl_len < 0) {
        return CRM_ERR_INTERNAL;
    }

    size_t total_size = (size_t)status_len +
                        resp->headers_len +
                        (size_t)cl_len +
                        2 + /* Final CRLF */
                        resp->body_len;

    char *buffer = arena_alloc(resp->arena, total_size + 1, 1);
    if (buffer == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    assemble_response(resp, buffer, status_line, status_len, content_len_header, cl_len);

    *out_buffer = buffer;
    *out_len = total_size;

    CRM_ASSERT(*out_len == total_size);
    return CRM_OK;
}

CrmError http_response_build_iovec(HttpResponse *resp,
                                     const char **out_headers, size_t *out_headers_len,
                                     const char **out_body, size_t *out_body_len)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(out_headers);
    CRM_CHECK_NULL(out_headers_len);
    CRM_CHECK_NULL(out_body);
    CRM_CHECK_NULL(out_body_len);

    CRM_CHECK(add_connection_headers(resp));

    char status_line[64];
    int status_len;
    CRM_CHECK(build_status_line(resp, status_line, sizeof(status_line), &status_len));

    /* For file-based responses, use file_size; otherwise use body_len */
    size_t content_length = (resp->file_fd >= 0) ? resp->file_size : resp->body_len;

    char content_len_header[64];
    int cl_len = snprintf(content_len_header, sizeof(content_len_header),
                          "Content-Length: %zu\r\n", content_length);

    if (cl_len < 0) {
        return CRM_ERR_INTERNAL;
    }

    /* Assemble headers: status line + headers + content-length + final CRLF */
    size_t header_size = (size_t)status_len +
                         resp->headers_len +
                         (size_t)cl_len +
                         2; /* Final CRLF */

    char *header_buffer = arena_alloc(resp->arena, header_size + 1, 1);
    if (header_buffer == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }

    /* Build complete header block */
    char *p = header_buffer;
    memcpy(p, status_line, (size_t)status_len);
    p += status_len;
    memcpy(p, resp->headers_buf, resp->headers_len);
    p += resp->headers_len;
    memcpy(p, content_len_header, (size_t)cl_len);
    p += cl_len;
    memcpy(p, "\r\n", 2);
    p += 2;
    *p = '\0';

    *out_headers = header_buffer;
    *out_headers_len = header_size;
    *out_body = resp->body_buf;
    *out_body_len = resp->body_len;

    CRM_ASSERT(*out_headers_len == header_size);
    return CRM_OK;
}

/* Helper implementations */

/* Add security headers to all responses */
static CrmError add_security_headers(HttpResponse *resp)
{
    CRM_ASSERT(resp != NULL);

    /* Content Security Policy - comprehensive protection against XSS and injection attacks
     *
     * style-src 'unsafe-inline' rationale:
     * - HTMX 1.9.10 injects inline styles for loading indicators (.htmx-indicator)
     * - For a personal CRM with controlled codebase, XSS via CSS injection is low risk
     * - script-src remains strict ('self' only) for strong XSS protection
     * - Alternative: set htmx.config.includeIndicatorStyles=false and use CSS-only indicators
     *
     * Security tradeoff: Allow inline styles for HTMX functionality while maintaining
     * strict script-src policy. This is acceptable for personal/internal applications.
     */
    CRM_CHECK(http_response_add_header(resp, "Content-Security-Policy",
        "default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; frame-ancestors 'none'"));

    /* Prevent MIME sniffing */
    CRM_CHECK(http_response_add_header(resp, "X-Content-Type-Options", "nosniff"));

    /* Prevent clickjacking */
    CRM_CHECK(http_response_add_header(resp, "X-Frame-Options", "DENY"));

    /* HTTP Strict Transport Security - enforce HTTPS (only if HTTPS) */
    CRM_CHECK(http_response_add_header(resp, "Strict-Transport-Security",
        "max-age=31536000; includeSubDomains"));

    /* Control referrer information */
    CRM_CHECK(http_response_add_header(resp, "Referrer-Policy", "strict-origin-when-cross-origin"));

    return CRM_OK;
}

CrmError http_response_html(HttpResponse *resp, const char *html, size_t len)
{
    CRM_CHECK(http_response_set_content_type(resp, "text/html; charset=utf-8"));
    CRM_CHECK(http_response_write(resp, html, len));
    return CRM_OK;
}

CrmError http_response_json(HttpResponse *resp, const char *json, size_t len)
{
    CRM_CHECK(http_response_set_content_type(resp, "application/json"));
    CRM_CHECK(http_response_write(resp, json, len));
    return CRM_OK;
}

CrmError http_response_redirect(HttpResponse *resp, const char *location)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(location);

    CRM_CHECK(http_response_set_status(resp, HTTP_302_FOUND));
    CRM_CHECK(http_response_add_header(resp, "Location", location));

    /* NOTE: Do NOT send HX-Redirect here - it should only be sent for HTMX requests.
     * Handlers that support HTMX should check req->is_htmx and send HX-Redirect manually.
     * This function is for standard HTTP redirects only. */

    return CRM_OK;
}

CrmError http_response_error(HttpResponse *resp, HttpStatus status, const char *message, const HttpRequest *req)
{
    return http_response_error_ex(resp, status, message, req);
}

CrmError http_response_error_ex(HttpResponse *resp, HttpStatus status,
                                  const char *message, const HttpRequest *req)
{
    CRM_CHECK_NULL(resp);

    CRM_CHECK(http_response_set_status(resp, status));
    CRM_CHECK(http_response_set_content_type(resp, "text/html; charset=utf-8"));

    const char *status_text = http_status_text(status);
    const char *error_message = message ? message : status_text;

    /* Add HX-Trigger header for HTMX error events on 4xx/5xx errors
     * Only send HX-Trigger for actual htmx requests to avoid errors
     * when browser fetches non-htmx resources like favicon.ico */
    if (status >= 400 && req && req->is_htmx) {
        /* Get current timestamp - NASA Rule 7: check return value */
        time_t now = time(NULL);
        if (now == (time_t)-1) {
            now = 0;  /* Fallback if time() fails */
        }

        /* Build JSON event payload with enhanced context */
        /* NASA Rule 2: bounded buffer (512 bytes) with overflow check */
        char trigger_value[512];
        int written;

        /* Include path if available, otherwise omit it */
        const char *path = (req && req->path) ? req->path : "";

        if (req && req->path) {
            /* NASA Rule 5: check buffer boundaries before write */
            written = snprintf(trigger_value, sizeof(trigger_value),
                              "{\"showError\": {\"message\": \"%s\", \"status\": %d, \"timestamp\": %ld, \"path\": \"%s\"}}",
                              error_message, (int)status, (long)now, path);
        } else {
            written = snprintf(trigger_value, sizeof(trigger_value),
                              "{\"showError\": {\"message\": \"%s\", \"status\": %d, \"timestamp\": %ld}}",
                              error_message, (int)status, (long)now);
        }

        /* NASA Rule 7: check snprintf return value for overflow */
        if (written > 0 && (size_t)written < sizeof(trigger_value)) {
            CRM_CHECK(http_response_add_header(resp, "HX-Trigger", trigger_value));
        } else {
            /* Fallback: minimal error event if message too long */
            CRM_CHECK(http_response_add_header(resp, "HX-Trigger", "{\"showError\": {}}"));
        }
    }

    CRM_CHECK(http_response_writef(resp,
        "<!DOCTYPE html><html><head><title>%d %s</title></head>"
        "<body><h1>%d %s</h1><p>%s</p></body></html>",
        status, status_text, status, status_text,
        error_message));

    return CRM_OK;
}

CrmError http_response_not_found(HttpResponse *resp, const HttpRequest *req)
{
    return http_response_error_ex(resp, HTTP_404_NOT_FOUND,
                                   "The requested resource was not found.", req);
}

CrmError http_response_set_session_cookie(HttpResponse *resp, const char *session_id)
{
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(session_id);

    /* Validate session_id length - NASA Rule 5: assertions */
    size_t session_len = strlen(session_id);
    CRM_ASSERT(session_len > 0 && session_len <= 64);
    (void)session_len;  /* Silence unused warning in release builds */

    /* Build cookie header with security flags - NASA Rule 2: bounded buffer
     * HttpOnly: Prevents JavaScript access (XSS protection)
     * SameSite=Strict: Prevents CSRF via cross-site requests
     * Secure: Cookie only sent over HTTPS (cookie theft protection)
     * Path=/: Cookie valid for entire site */
    char cookie_value[256];
    int written = snprintf(cookie_value, sizeof(cookie_value),
                           "session=%s; HttpOnly; SameSite=Strict; Secure; Path=/",
                           session_id);

    /* NASA Rule 7: Check return value */
    if (written < 0 || (size_t)written >= sizeof(cookie_value)) {
        return CRM_ERR_OVERFLOW;
    }

    CRM_ASSERT(written > 0);
    return http_response_add_header(resp, "Set-Cookie", cookie_value);
}

CrmError http_response_set_file(HttpResponse *resp, int file_fd, size_t file_size)
{
    CRM_CHECK_NULL(resp);

    if (file_fd < 0) {
        return CRM_ERR_INVALID_ARG;
    }

    resp->file_fd = file_fd;
    resp->file_size = file_size;
    resp->body_len = 0;  /* No body buffer needed for file responses */

    return CRM_OK;
}
