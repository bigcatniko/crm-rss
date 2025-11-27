#ifndef CRM_HTTP_RESPONSE_H
#define CRM_HTTP_RESPONSE_H

/*
 * LifeCRM - HTTP Response Builder
 *
 * Arena-based response construction.
 * Supports streaming large responses.
 */

#include "core/error.h"
#include "core/arena.h"
#include "server.h"

/*
 * Initialize response builder.
 *
 * @param resp Response to initialize
 * @param arena Arena for allocations
 * @return CRM_OK on success
 */
CrmError http_response_init(HttpResponse *resp, Arena *arena);

/*
 * Set response status code.
 */
CrmError http_response_set_status(HttpResponse *resp, HttpStatus status);

/*
 * Add response header.
 *
 * @param resp Response
 * @param name Header name
 * @param value Header value
 * @return CRM_OK on success
 */
CrmError http_response_add_header(HttpResponse *resp, const char *name, const char *value);

/*
 * Set Content-Type header.
 */
CrmError http_response_set_content_type(HttpResponse *resp, const char *content_type);

/*
 * Write data to response body.
 *
 * @param resp Response
 * @param data Data to write
 * @param len Length of data
 * @return CRM_OK on success
 */
CrmError http_response_write(HttpResponse *resp, const char *data, size_t len);

/*
 * Write null-terminated string to response body.
 */
CrmError http_response_write_str(HttpResponse *resp, const char *str);

/*
 * Write formatted string to response body.
 */
CrmError http_response_writef(HttpResponse *resp, const char *fmt, ...);

/*
 * Build final response buffer.
 *
 * @param resp Response
 * @param out_buffer Output buffer (points into arena)
 * @param out_len Output buffer length
 * @return CRM_OK on success
 */
CrmError http_response_build(HttpResponse *resp, const char **out_buffer, size_t *out_len);

/*
 * Build response for writev() - returns separate header and body components.
 * More efficient than http_response_build() which requires memcpy assembly.
 *
 * @param resp Response
 * @param out_headers Output header buffer (points into arena)
 * @param out_headers_len Output header buffer length
 * @param out_body Output body buffer (points into arena, may be NULL if no body)
 * @param out_body_len Output body buffer length
 * @return CRM_OK on success
 */
CrmError http_response_build_iovec(HttpResponse *resp,
                                     const char **out_headers, size_t *out_headers_len,
                                     const char **out_body, size_t *out_body_len);

/*
 * Get status text for status code.
 */
const char *http_status_text(HttpStatus status);

/* Common response helpers */

/*
 * Send HTML response.
 */
CrmError http_response_html(HttpResponse *resp, const char *html, size_t len);

/*
 * Send JSON response.
 */
CrmError http_response_json(HttpResponse *resp, const char *json, size_t len);

/*
 * Send redirect response.
 */
CrmError http_response_redirect(HttpResponse *resp, const char *location);

/*
 * Send error response with htmx support.
 *
 * @param resp Response
 * @param status HTTP status code
 * @param message Error message
 * @param req Optional request (can be NULL) - used to check is_htmx flag for HX-Trigger
 * @return CRM_OK on success
 */
CrmError http_response_error(HttpResponse *resp, HttpStatus status, const char *message, const HttpRequest *req);

/*
 * Send error response with extended context (request path, timestamp).
 *
 * @param resp Response
 * @param status HTTP status code
 * @param message Error message
 * @param req Optional request (can be NULL) - used to include path in error payload
 * @return CRM_OK on success
 */
CrmError http_response_error_ex(HttpResponse *resp, HttpStatus status,
                                  const char *message, const HttpRequest *req);

/*
 * Send 404 Not Found.
 *
 * @param resp Response
 * @param req Optional request (can be NULL) - used to check is_htmx flag
 * @return CRM_OK on success
 */
CrmError http_response_not_found(HttpResponse *resp, const HttpRequest *req);

/*
 * Set session cookie on response.
 *
 * @param resp Response
 * @param session_id Session ID value
 * @return CRM_OK on success
 *
 * Sets cookie with:
 * - HttpOnly flag to prevent XSS access
 * - SameSite=Strict to prevent CSRF via cross-site requests
 * - Path=/ for site-wide access
 */
CrmError http_response_set_session_cookie(HttpResponse *resp, const char *session_id);

/*
 * Set up file-based response for sendfile() optimization.
 * Used for static file serving to avoid copying data through userspace.
 *
 * @param resp Response
 * @param file_fd File descriptor (ownership transferred to response)
 * @param file_size File size in bytes
 * @return CRM_OK on success
 *
 * Note: File descriptor will be closed when connection closes.
 */
CrmError http_response_set_file(HttpResponse *resp, int file_fd, size_t file_size);

#endif /* CRM_HTTP_RESPONSE_H */
