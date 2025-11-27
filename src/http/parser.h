#ifndef CRM_HTTP_PARSER_H
#define CRM_HTTP_PARSER_H

/*
 * LifeCRM - HTTP Request Parser
 *
 * Zero-copy HTTP/1.1 request parsing.
 * Modifies input buffer in-place (null-terminates strings).
 *
 * NASA Rule 2: All parsing bounded by CRM_MAX_* constants.
 */

#include <stddef.h>
#include "core/error.h"
#include "core/arena.h"
#include "server.h"

/*
 * Parse HTTP request from buffer.
 *
 * @param buffer Request data (will be modified in-place)
 * @param len Length of data in buffer
 * @param out_req Output parsed request (pointers into buffer)
 * @return CRM_OK on success, CRM_ERR_PARSE_FAILED on invalid request
 *
 * @pre buffer != NULL && out_req != NULL
 * @pre len <= CRM_MAX_HEADER_SIZE + CRM_MAX_BODY_SIZE
 * @post on success, out_req fields point into buffer
 */
CrmError http_parse_request(char *buffer, size_t len, HttpRequest *out_req);

/*
 * Parse URL-encoded form data.
 *
 * @param body Form body string
 * @param body_len Length of body
 * @param arena Arena for decoded values
 * @param out_params Output parameter map
 * @param max_params Maximum parameters to parse
 * @param out_count Actual number of parameters
 * @return CRM_OK on success
 */
typedef struct {
    const char *key;
    const char *value;
} FormParam;

CrmError http_parse_form(const char *body, size_t body_len,
                         Arena *arena,
                         FormParam *out_params, size_t max_params,
                         size_t *out_count);

/*
 * URL-decode string in place.
 *
 * @param str String to decode (modified in place)
 * @return Decoded length
 */
size_t http_url_decode(char *str);

/*
 * Parse query string from URL.
 *
 * @param query Query string (after '?')
 * @param arena Arena for values
 * @param out_params Output parameters
 * @param max_params Maximum parameters
 * @param out_count Actual count
 * @return CRM_OK on success
 */
CrmError http_parse_query(char *query, Arena *arena,
                          FormParam *out_params, size_t max_params,
                          size_t *out_count);

/*
 * Apply _method override for progressive enhancement.
 *
 * For POST requests with _method=DELETE (or PUT), overrides req->method.
 * Enables form fallback when JavaScript/HTMX is disabled.
 *
 * @param req Request to check/modify
 * @param arena Arena for form parsing
 * @return CRM_OK always (override is optional)
 *
 * NASA Rule 4: <30 lines
 */
CrmError http_apply_method_override(HttpRequest *req, Arena *arena);

#endif /* CRM_HTTP_PARSER_H */
