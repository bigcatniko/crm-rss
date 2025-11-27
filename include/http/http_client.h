#ifndef CRM_HTTP_CLIENT_H
#define CRM_HTTP_CLIENT_H

/*
 * LifeCRM - HTTP Client Implementation
 *
 * Fetches RSS feeds from external URLs.
 * Follows NASA Power of Ten Rules.
 * SSRF protection: blocks private IP ranges.
 *
 * Security features:
 * - Private IP blocking (10.0.0.0/8, 172.16.0.0/12, 192.168.0.0/16, 127.0.0.0/8)
 * - Redirect limit (max 5)
 * - Response size limit (10MB)
 * - Connect/read timeouts
 * - Input validation
 */

#include "core/arena.h"
#include "core/error.h"
#include <stddef.h>
#include <stdbool.h>

/* NASA Rule 2: Fixed upper bounds */
#define HTTP_CLIENT_MAX_REDIRECTS 5
#define HTTP_CLIENT_TIMEOUT_MS 30000
#define HTTP_CLIENT_MAX_RESPONSE_SIZE (2 * 1024 * 1024)
#define HTTP_CLIENT_MAX_URL_LENGTH 2048
#define HTTP_CLIENT_MAX_HOST_LENGTH 256
#define HTTP_CLIENT_MAX_PATH_LENGTH 2048
#define HTTP_CLIENT_MAX_HEADER_SIZE 8192

/* Response structure - all data allocated from arena */
typedef struct {
    int status_code;
    const char *content_type;
    const char *body;
    size_t body_len;
} HttpClientResponse;

/*
 * Fetch URL via HTTP GET.
 *
 * @param arena Allocator for response data (non-null)
 * @param url Full URL starting with http:// (non-null, max 2048 chars)
 * @param response Output response struct (non-null)
 * @return CRM_OK on success
 *         CRM_ERR_INVALID_ARG for malformed URL or private IP
 *         CRM_ERR_IO_FAILED for network errors
 *         CRM_ERR_TIMEOUT for timeouts
 *         CRM_ERR_OVERFLOW for responses exceeding size limit
 *         CRM_ERR_NOT_FOUND for 404 (response still populated)
 *
 * @pre arena != NULL && url != NULL && response != NULL
 * @post On CRM_OK: response contains fetched data
 *
 * Features:
 * - Follows redirects (3xx) up to HTTP_CLIENT_MAX_REDIRECTS
 * - Handles chunked Transfer-Encoding
 * - Handles Content-Length
 * - SSRF protection via http_client_url_is_safe()
 * - Timeout protection
 *
 * Limitations:
 * - HTTP only (no HTTPS/TLS)
 * - GET method only
 * - IPv4 only
 */
CrmError http_client_get(Arena *arena, const char *url, HttpClientResponse *response);

/*
 * Check if URL is safe to fetch (SSRF protection).
 *
 * @param url Full URL to check (non-null)
 * @return true if URL points to public internet
 *         false if URL points to private/local IP ranges
 *
 * Blocks:
 * - 10.0.0.0/8 (private)
 * - 172.16.0.0/12 (private)
 * - 192.168.0.0/16 (private)
 * - 127.0.0.0/8 (localhost)
 * - 169.254.0.0/16 (link-local)
 * - 0.0.0.0/8 (invalid)
 * - 224.0.0.0/4 (multicast)
 * - 240.0.0.0/4 (reserved)
 *
 * @pre url != NULL
 */
bool http_client_url_is_safe(const char *url);

#endif /* CRM_HTTP_CLIENT_H */
