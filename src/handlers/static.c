/*
 * LifeCRM - Static File Handler Implementation
 *
 * Serves CSS and JS files.
 * Security: Path traversal prevention with URL decode + realpath validation.
 * NASA Rule 4: All functions <60 lines.
 * NASA Rule 6: No global state - base_dir passed via user_data.
 */

#define _DEFAULT_SOURCE  /* For PATH_MAX and realpath on glibc */

#include "handlers/static.h"
#include "render/html.h"  /* For http_response_error via response.h */
#include "http/parser.h"
#include "util/log.h"
#include "util/string.h"
#include "config.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/sendfile.h>
#endif

/* Static handler context - passed via user_data */
typedef struct {
    const char *base_dir;
} StaticCtx;

/* Get content type from file extension */
static const char *get_content_type(const char * restrict path)
{
    CRM_ASSERT(path != NULL);

    if (str_ends_with(path, ".css")) return "text/css; charset=utf-8";
    if (str_ends_with(path, ".js")) return "application/javascript; charset=utf-8";
    if (str_ends_with(path, ".html")) return "text/html; charset=utf-8";
    if (str_ends_with(path, ".ico")) return "image/x-icon";
    if (str_ends_with(path, ".png")) return "image/png";
    if (str_ends_with(path, ".jpg") || str_ends_with(path, ".jpeg")) return "image/jpeg";
    if (str_ends_with(path, ".svg")) return "image/svg+xml";

    return "application/octet-stream";
}

/* Validate path stays within base directory using realpath */
static bool validate_path_within_dir(const char * restrict filepath,
                                     const char * restrict base_dir)
{
    CRM_ASSERT(filepath != NULL);
    CRM_ASSERT(base_dir != NULL);

    char resolved_path[PATH_MAX];
    char resolved_base[PATH_MAX];

    if (realpath(base_dir, resolved_base) == NULL) return false;
    if (realpath(filepath, resolved_path) == NULL) return false;

    size_t base_len = strlen(resolved_base);
    if (strncmp(resolved_path, resolved_base, base_len) != 0) return false;
    if (resolved_path[base_len] != '\0' && resolved_path[base_len] != '/') return false;

    CRM_ASSERT(base_len > 0);
    return true;
}

/* Extract and validate filename from request path */
static CrmError extract_filename(const char * restrict path,
                                 char * restrict filename, size_t filename_size)
{
    CRM_ASSERT(path != NULL);
    CRM_ASSERT(filename != NULL);
    CRM_ASSERT(filename_size > 0);

    /* Handle /favicon.ico at root level */
    if (strcmp(path, "/favicon.ico") == 0) {
        size_t path_len = strlen("favicon.ico");
        if (path_len >= filename_size) return CRM_ERR_NOT_FOUND;
        memcpy(filename, "favicon.ico", path_len + 1);
        return CRM_OK;
    }

    /* Handle /static/ prefix paths */
    if (strncmp(path, "/static/", 8) != 0) return CRM_ERR_NOT_FOUND;

    size_t path_len = strlen(path + 8);
    if (path_len >= filename_size) return CRM_ERR_NOT_FOUND;

    memcpy(filename, path + 8, path_len + 1);
    http_url_decode(filename);

    /* Security: Check for path traversal sequences */
    if (strstr(filename, "..") != NULL ||
        strstr(filename, "//") != NULL ||
        filename[0] == '/' ||
        filename[0] == '\0') {
        return CRM_ERR_INVALID_ARG;
    }

    CRM_ASSERT(strlen(filename) < filename_size);
    return CRM_OK;
}

/* Get file size using stat */
static CrmError get_file_size(const char * restrict filepath, size_t * restrict out_size)
{
    CRM_ASSERT(filepath != NULL);
    CRM_ASSERT(out_size != NULL);

    struct stat st;
    if (stat(filepath, &st) < 0) {
        return CRM_ERR_NOT_FOUND;
    }

    if (!S_ISREG(st.st_mode)) {
        return CRM_ERR_INVALID_ARG;
    }

    if (st.st_size <= 0 || st.st_size > 10 * 1024 * 1024) {
        return CRM_ERR_OVERFLOW;
    }

    *out_size = (size_t)st.st_size;
    return CRM_OK;
}

/* Read file into buffer - helper for handler_static
 * NASA Rule 4: <60 lines */
static CrmError read_file_contents(const char *filepath, size_t file_size,
                                   char *buffer, size_t buffer_size)
{
    CRM_ASSERT(filepath != NULL);
    CRM_ASSERT(buffer != NULL);
    CRM_ASSERT(file_size <= buffer_size);

    int fd = open(filepath, O_RDONLY);
    if (fd < 0) return CRM_ERR_NOT_FOUND;

    size_t total_read = 0;
    while (total_read < file_size) {
        ssize_t n = read(fd, buffer + total_read, file_size - total_read);
        if (n < 0) {
            close(fd);
            return CRM_ERR_IO_FAILED;
        }
        if (n == 0) break;  /* EOF */
        total_read += (size_t)n;
    }

    close(fd);
    return (total_read == file_size) ? CRM_OK : CRM_ERR_IO_FAILED;
}

/* Handler for static files - NASA Rule 4: <60 lines
 * Reads file directly into response (WSL compatible - sendfile doesn't work) */
static CrmError handler_static(const HttpRequest *req, HttpResponse *resp, void *user_data)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(resp);
    CRM_CHECK_NULL(user_data);

    StaticCtx *ctx = (StaticCtx *)user_data;
    CRM_ASSERT(ctx->base_dir != NULL);

    /* Extract and validate filename */
    char filename[256];
    CrmError err = extract_filename(req->path, filename, sizeof(filename));
    if (err == CRM_ERR_INVALID_ARG) {
        log_warn("Path traversal attempt blocked");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Forbidden", req);
    }
    if (err != CRM_OK) return http_response_not_found(resp, req);

    /* Build and validate full path */
    char filepath[512];
    int written = snprintf(filepath, sizeof(filepath), "%s/%s", ctx->base_dir, filename);
    if (written < 0 || (size_t)written >= sizeof(filepath)) {
        return http_response_not_found(resp, req);
    }

    if (!validate_path_within_dir(filepath, ctx->base_dir)) {
        log_warn("Path traversal via symlink blocked");
        return http_response_error(resp, HTTP_403_FORBIDDEN, "Forbidden", req);
    }

    /* Get file size */
    size_t file_size;
    err = get_file_size(filepath, &file_size);
    if (err == CRM_ERR_NOT_FOUND) return http_response_not_found(resp, req);
    if (err == CRM_ERR_OVERFLOW) return http_response_error(resp, HTTP_413_TOO_LARGE, "File too large", req);
    if (err != CRM_OK) return http_response_error(resp, HTTP_500_INTERNAL_ERROR, "Stat error", req);

    /* Set response headers */
    CRM_CHECK(http_response_set_content_type(resp, get_content_type(filename)));
    CRM_CHECK(http_response_add_header(resp, "Cache-Control", "public, max-age=3600"));

    /* Read file directly into response body (stack buffer for small files) */
    char file_buf[65536];  /* 64KB max for static files */
    if (file_size > sizeof(file_buf)) {
        return http_response_error(resp, HTTP_413_TOO_LARGE, "File too large", req);
    }

    err = read_file_contents(filepath, file_size, file_buf, sizeof(file_buf));
    if (err != CRM_OK) return http_response_not_found(resp, req);

    CRM_CHECK(http_response_write(resp, file_buf, file_size));
    return CRM_OK;
}

/* Static context - allocated once at startup */
static StaticCtx g_static_ctx;

CrmError static_register_routes(HttpServer *server, const char *static_dir)
{
    CRM_CHECK_NULL(server);
    CRM_ASSERT(static_dir != NULL);

    g_static_ctx.base_dir = static_dir ? static_dir : CRM_STATIC_DIR;

    /* Register main static files route */
    HttpRoute route = {
        .method = HTTP_GET,
        .pattern = "/static/*",
        .handler = handler_static,
        .user_data = &g_static_ctx
    };
    CRM_CHECK(http_server_add_route(server, &route));

    /* Register favicon.ico at root (browsers expect it there) */
    HttpRoute favicon_get_route = {
        .method = HTTP_GET,
        .pattern = "/favicon.ico",
        .handler = handler_static,
        .user_data = &g_static_ctx
    };
    CRM_CHECK(http_server_add_route(server, &favicon_get_route));

    HttpRoute favicon_head_route = {
        .method = HTTP_HEAD,
        .pattern = "/favicon.ico",
        .handler = handler_static,
        .user_data = &g_static_ctx
    };
    CRM_CHECK(http_server_add_route(server, &favicon_head_route));

    CRM_ASSERT(g_static_ctx.base_dir != NULL);
    return CRM_OK;
}
