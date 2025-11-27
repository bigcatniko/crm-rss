/*
 * LifeCRM - HTTP Request Parser Implementation
 *
 * Zero-copy parsing with in-place string termination.
 * NASA Rule 2: All loops bounded.
 * NASA Rule 5: Assertions on bounds.
 */

#include "http/parser.h"
#include "core/arena.h"
#include "config.h"
#include "util/string.h"

#include <string.h>
#include <ctype.h>

/* Parse HTTP method */
static CrmError parse_method(const char *str, size_t len, HttpMethod *out_method)
{
    CRM_ASSERT(str != NULL);
    CRM_ASSERT(out_method != NULL);

    if (len == 3 && strncmp(str, "GET", 3) == 0) {
        *out_method = HTTP_GET;
    } else if (len == 4 && strncmp(str, "POST", 4) == 0) {
        *out_method = HTTP_POST;
    } else if (len == 3 && strncmp(str, "PUT", 3) == 0) {
        *out_method = HTTP_PUT;
    } else if (len == 6 && strncmp(str, "DELETE", 6) == 0) {
        *out_method = HTTP_DELETE;
    } else if (len == 5 && strncmp(str, "PATCH", 5) == 0) {
        *out_method = HTTP_PATCH;
    } else if (len == 4 && strncmp(str, "HEAD", 4) == 0) {
        *out_method = HTTP_HEAD;
    } else if (len == 7 && strncmp(str, "OPTIONS", 7) == 0) {
        *out_method = HTTP_OPTIONS;
    } else {
        return CRM_ERR_PARSE_FAILED;
    }

    return CRM_OK;
}

/* Find CRLF in buffer */
static char *find_crlf(char *buf, size_t len)
{
    CRM_ASSERT(buf != NULL);

    /* NASA Rule 2: bounded search */
    for (size_t i = 0; i + 1 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n') {
            return buf + i;
        }
    }
    return NULL;
}

/* Parse request line: METHOD SP URI SP VERSION - returns cursor after line */
static CrmError parse_request_line(char *buffer, size_t len, HttpRequest *req, char **out_cursor)
{
    CRM_ASSERT(buffer != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(out_cursor != NULL);

    char *line_end = find_crlf(buffer, len);
    if (line_end == NULL) return CRM_ERR_PARSE_FAILED;
    *line_end = '\0';

    /* Method */
    char *cursor = buffer;
    char *space = strchr(cursor, ' ');
    if (space == NULL) return CRM_ERR_PARSE_FAILED;
    *space = '\0';
    CRM_CHECK(parse_method(cursor, (size_t)(space - cursor), &req->method));
    cursor = space + 1;

    /* URI */
    space = strchr(cursor, ' ');
    if (space == NULL) return CRM_ERR_PARSE_FAILED;
    *space = '\0';
    req->uri = cursor;
    if (strlen(req->uri) > CRM_MAX_URI_LENGTH) return CRM_ERR_PARSE_FAILED;

    /* Split path and query */
    req->path = cursor;
    char *query_start = strchr(cursor, '?');
    if (query_start != NULL) {
        *query_start = '\0';
        req->query = query_start + 1;
    }
    cursor = space + 1;

    /* HTTP Version: HTTP/major.minor */
    if (strncmp(cursor, "HTTP/", 5) == 0) {
        cursor += 5;
        /* Parse major version */
        if (*cursor >= '0' && *cursor <= '9') {
            req->http_version_major = *cursor - '0';
            cursor++;
        }
        /* Skip dot */
        if (*cursor == '.') {
            cursor++;
        }
        /* Parse minor version */
        if (*cursor >= '0' && *cursor <= '9') {
            req->http_version_minor = *cursor - '0';
        }
    } else {
        /* Default to HTTP/1.0 if version not parseable */
        req->http_version_major = 1;
        req->http_version_minor = 0;
    }

    *out_cursor = line_end + 2;
    return CRM_OK;
}

/* Extract session ID from cookie header value - bounded by NASA Rule 2 */
static void extract_session_from_cookie(const char *cookie_str, char *session_id_out)
{
    CRM_ASSERT(cookie_str != NULL);
    CRM_ASSERT(session_id_out != NULL);

    const char *session_key = "session=";
    const size_t session_key_len = 8;

    /* Search for "session=" in cookie string - bounded by header length */
    for (size_t search_pos = 0; cookie_str[search_pos] != '\0' && search_pos < CRM_MAX_HEADER_SIZE; search_pos++) {
        /* Check if we found "session=" at current position */
        if (strncmp(&cookie_str[search_pos], session_key, session_key_len) == 0) {
            /* Extract session value - NASA Rule 2: bounded copy */
            const char *value_start = &cookie_str[search_pos + session_key_len];
            size_t value_idx = 0;

            /* Copy up to 64 chars or until ';' or end - bounded loop */
            for (size_t copy_idx = 0; copy_idx < 64 && value_start[copy_idx] != '\0' &&
                 value_start[copy_idx] != ';' && value_start[copy_idx] != ' '; copy_idx++) {
                session_id_out[value_idx++] = value_start[copy_idx];
            }
            session_id_out[value_idx] = '\0';
            return;
        }

        /* Skip to next cookie (after ';') if session not found yet */
        if (cookie_str[search_pos] == ';') {
            /* Skip whitespace after semicolon */
            while (cookie_str[search_pos + 1] == ' ' && search_pos < CRM_MAX_HEADER_SIZE) {
                search_pos++;
            }
        }
    }
}

/* Handle special headers: HX-Request, Connection, Cookie */
static void handle_special_header(const HttpHeader *header, HttpRequest *req)
{
    CRM_ASSERT(header != NULL);
    CRM_ASSERT(req != NULL);

    if (str_eq_nocase(header->name, "HX-Request")) {
        req->is_htmx = 1;
    } else if (str_eq_nocase(header->name, "Connection")) {
        /* Check Connection header value */
        if (str_eq_nocase(header->value, "keep-alive")) {
            req->keep_alive = 1;
        } else if (str_eq_nocase(header->value, "close")) {
            req->keep_alive = 0;
        }
    } else if (str_eq_nocase(header->name, "Cookie")) {
        /* Parse Cookie header for session=<value> */
        extract_session_from_cookie(header->value, req->session_id);
    }
}

/* Parse single header line into name/value pair - returns cursor after line */
static CrmError parse_single_header(char *cursor, char *buffer, size_t len,
                                    HttpHeader *out_header, char **out_cursor, int *end_of_headers)
{
    CRM_ASSERT(cursor != NULL);
    CRM_ASSERT(buffer != NULL);
    CRM_ASSERT(out_header != NULL);
    CRM_ASSERT(out_cursor != NULL);
    CRM_ASSERT(end_of_headers != NULL);

    *end_of_headers = 0;

    size_t remaining = len - (size_t)(cursor - buffer);
    if (remaining < 2) {
        return CRM_ERR_PARSE_FAILED;
    }

    /* Check for end of headers (CRLFCRLF) */
    if (cursor[0] == '\r' && cursor[1] == '\n') {
        *out_cursor = cursor + 2;
        *end_of_headers = 1;
        return CRM_OK;
    }

    /* Find end of line */
    char *line_end = find_crlf(cursor, remaining);
    if (line_end == NULL) {
        return CRM_ERR_PARSE_FAILED;
    }
    *line_end = '\0';

    /* Find colon separator */
    char *colon = strchr(cursor, ':');
    if (colon == NULL) {
        /* Malformed header line - skip it */
        *out_cursor = line_end + 2;
        return CRM_ERR_PARSE_FAILED;
    }
    *colon = '\0';

    /* Store header name */
    out_header->name = cursor;

    /* Skip leading whitespace in value - NASA Rule 2: bounded */
    char *value = colon + 1;
    for (size_t ws = 0; ws < CRM_MAX_HEADER_SIZE && (*value == ' ' || *value == '\t'); ws++) {
        value++;
    }
    out_header->value = value;

    *out_cursor = line_end + 2;
    return CRM_OK;
}

/* Parse headers until CRLFCRLF - returns cursor after headers */
static CrmError parse_headers(char *cursor, char *buffer, size_t len, HttpRequest *req, char **out_cursor)
{
    CRM_ASSERT(cursor != NULL);
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(out_cursor != NULL);

    req->header_count = 0;

    /* Parse individual header lines - NASA Rule 2: bounded */
    for (uint32_t i = 0; i < CRM_MAX_HEADERS; i++) {
        HttpHeader header = {0};
        int end_of_headers = 0;
        CrmError err = parse_single_header(cursor, buffer, len, &header, &cursor, &end_of_headers);

        if (end_of_headers) {
            break;
        }

        /* Skip malformed headers but continue parsing */
        if (err != CRM_OK) {
            continue;
        }

        /* Store parsed header */
        req->headers[req->header_count] = header;
        req->header_count++;
    }

    /* Process special headers - NASA Rule 2: bounded */
    for (uint32_t i = 0; i < req->header_count; i++) {
        handle_special_header(&req->headers[i], req);
    }

    /* Apply default keep-alive based on HTTP version if no Connection header */
    int found_connection = 0;
    for (uint32_t i = 0; i < req->header_count; i++) {
        if (str_eq_nocase(req->headers[i].name, "Connection")) {
            found_connection = 1;
            break;
        }
    }
    if (!found_connection && req->header_count > 0) {
        /* HTTP/1.1 defaults to keep-alive, HTTP/1.0 defaults to close */
        req->keep_alive = (req->http_version_major == 1 && req->http_version_minor >= 1) ? 1 : 0;
    }

    /* NASA Rule 5: Post-loop assertions */
    CRM_ASSERT(req->header_count <= CRM_MAX_HEADERS);

    *out_cursor = cursor;
    return CRM_OK;
}

CrmError http_parse_request(char *buffer, size_t len, HttpRequest *out_req)
{
    CRM_CHECK_NULL(buffer);
    CRM_CHECK_NULL(out_req);
    CRM_ASSERT(len > 0 && len <= CRM_MAX_HEADER_SIZE + CRM_MAX_BODY_SIZE);

    memset(out_req, 0, sizeof(HttpRequest));

    char *cursor;
    CRM_CHECK(parse_request_line(buffer, len, out_req, &cursor));
    CRM_CHECK(parse_headers(cursor, buffer, len, out_req, &cursor));

    /* Body */
    size_t header_len = (size_t)(cursor - buffer);
    if (header_len < len) {
        out_req->body = cursor;
        out_req->body_len = len - header_len;
        if (out_req->body_len > CRM_MAX_BODY_SIZE) return CRM_ERR_PARSE_FAILED;
    }

    CRM_ASSERT(out_req->path != NULL);
    return CRM_OK;
}

size_t http_url_decode(char *str)
{
    CRM_ASSERT(str != NULL);

    char *src = str;
    char *dst = str;
    size_t max_len = strlen(str);

    /* NASA Rule 2: bounded by input string length */
    for (size_t i = 0; i < max_len && *src; i++) {
        if (*src == '%' && src[1] && src[2]) {
            /* Decode hex */
            char hex[3] = { src[1], src[2], '\0' };
            char *end;
            long val = strtol(hex, &end, 16);
            if (end == hex + 2 && val >= 0 && val <= 255) {
                *dst++ = (char)val;
                src += 3;
                i += 2;  /* Account for extra characters consumed */
                continue;
            }
        } else if (*src == '+') {
            *dst++ = ' ';
            src++;
            continue;
        }

        *dst++ = *src++;
    }

    *dst = '\0';
    return (size_t)(dst - str);
}

/* Helper: Parse single key=value pair from form data */
static CrmError parse_form_pair(char **cursor, FormParam *param)
{
    CRM_CHECK_NULL(cursor);
    CRM_CHECK_NULL(*cursor);
    CRM_CHECK_NULL(param);

    if (**cursor == '\0') {
        return CRM_ERR_NOT_FOUND;
    }

    char *key = *cursor;
    char *eq = strchr(*cursor, '=');
    char *amp = strchr(*cursor, '&');

    if (eq == NULL) {
        return CRM_ERR_NOT_FOUND;
    }

    *eq = '\0';
    char *value = eq + 1;

    if (amp != NULL && amp > eq) {
        *amp = '\0';
        *cursor = amp + 1;
    } else {
        *cursor = value + strlen(value);
    }

    http_url_decode(key);
    http_url_decode(value);

    param->key = key;
    param->value = value;

    return CRM_OK;
}

CrmError http_parse_form(const char *body, size_t body_len,
                         Arena *arena,
                         FormParam *out_params, size_t max_params,
                         size_t *out_count)
{
    CRM_CHECK_NULL(body);
    CRM_CHECK_NULL(arena);
    CRM_CHECK_NULL(out_params);
    CRM_CHECK_NULL(out_count);
    CRM_ASSERT(max_params > 0);

    *out_count = 0;

    if (body_len == 0) {
        return CRM_OK;
    }

    char *buf = arena_alloc(arena, body_len + 1, 1);
    if (buf == NULL) {
        return CRM_ERR_ALLOC_FAILED;
    }
    memcpy(buf, body, body_len);
    buf[body_len] = '\0';

    char *cursor = buf;
    size_t count = 0;

    for (size_t iter = 0; iter < body_len && count < max_params; iter++) {
        FormParam param;
        CrmError err = parse_form_pair(&cursor, &param);
        if (err != CRM_OK) {
            break;
        }

        out_params[count] = param;
        count++;
    }

    CRM_ASSERT(count <= max_params);
    CRM_ASSERT(cursor >= buf);

    *out_count = count;
    CRM_ASSERT(*out_count <= max_params);
    return CRM_OK;
}

CrmError http_parse_query(char *query, Arena *arena,
                          FormParam *out_params, size_t max_params,
                          size_t *out_count)
{
    CRM_CHECK_NULL(out_params);
    CRM_CHECK_NULL(out_count);

    if (query == NULL || *query == '\0') {
        *out_count = 0;
        return CRM_OK;
    }

    return http_parse_form(query, strlen(query), arena, out_params, max_params, out_count);
}

/* Request helper implementations */
const char *http_request_get_header(const HttpRequest *req, const char *name)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(name != NULL);

    for (uint32_t i = 0; i < req->header_count; i++) {
        if (str_eq_nocase(req->headers[i].name, name)) {
            return req->headers[i].value;
        }
    }

    return NULL;
}

CrmError http_request_get_form_value(const HttpRequest *req, const char *key, const char **out_value)
{
    CRM_CHECK_NULL(req);
    CRM_CHECK_NULL(key);
    CRM_CHECK_NULL(out_value);

    *out_value = NULL;

    /* This requires the form to have been parsed already */
    /* For simplicity, we parse inline here with stack allocation */
    if (req->body == NULL || req->body_len == 0) {
        return CRM_ERR_NOT_FOUND;
    }

    /* Simple search in body (key=value format) */
    /* TODO: Use proper form parsing with arena */

    return CRM_ERR_NOT_FOUND;
}

/* Apply _method override for progressive enhancement - NASA Rule 4: <30 lines */
CrmError http_apply_method_override(HttpRequest *req, Arena *arena)
{
    CRM_ASSERT(req != NULL);
    CRM_ASSERT(arena != NULL);

    /* Only process POST requests with body */
    if (req->method != HTTP_POST || req->body == NULL || req->body_len == 0) {
        return CRM_OK;
    }

    /* Parse form to find _method parameter */
    FormParam params[4];
    size_t param_count = 0;
    if (http_parse_form(req->body, req->body_len, arena, params, 4, &param_count) != CRM_OK) {
        return CRM_OK;  /* Continue with original method */
    }

    /* Look for _method override - NASA Rule 2: bounded loop */
    for (size_t i = 0; i < param_count && i < 4; i++) {
        if (params[i].key != NULL && strcmp(params[i].key, "_method") == 0) {
            if (strcmp(params[i].value, "DELETE") == 0) {
                req->method = HTTP_DELETE;
            } else if (strcmp(params[i].value, "PUT") == 0) {
                req->method = HTTP_PUT;
            } else if (strcmp(params[i].value, "PATCH") == 0) {
                req->method = HTTP_PATCH;
            }
            break;
        }
    }

    return CRM_OK;
}
