#ifndef CRM_HTTP_RATELIMIT_H
#define CRM_HTTP_RATELIMIT_H

/*
 * LifeCRM - Rate Limiting
 *
 * Token bucket algorithm for per-IP rate limiting.
 * Thread-safe with mutex protection when CRM_THREADING_ENABLED.
 * Fixed-size hash table for O(1) lookup/update.
 *
 * NASA Rule 2: All loops have fixed bounds
 * NASA Rule 3: No dynamic allocation after init
 * NASA Rule 5: High assertion density
 */

#include "core/error.h"
#include <stdbool.h>

/* Rate limiter handle */
typedef struct RateLimiter RateLimiter;

/*
 * Create rate limiter.
 * Pre-allocates all memory (NASA Rule 3).
 *
 * @param out Output rate limiter pointer
 * @param requests_per_second Tokens added per second
 * @param burst_size Maximum tokens (bucket capacity)
 * @param max_clients Maximum tracked IPs (bounded table)
 * @return CRM_OK on success, CRM_ERR_ALLOC_FAILED or CRM_ERR_INVALID_ARG on failure
 */
CrmError ratelimit_create(RateLimiter **out, int requests_per_second,
                          int burst_size, int max_clients);

/*
 * Destroy rate limiter.
 * Frees all allocated memory.
 *
 * @param rl Rate limiter to destroy (can be NULL)
 */
void ratelimit_destroy(RateLimiter *rl);

/*
 * Check if request is allowed.
 * Thread-safe when CRM_THREADING_ENABLED.
 *
 * Implements token bucket algorithm:
 * - Refills tokens based on elapsed time
 * - Consumes 1 token if available
 * - Returns false if no tokens available (rate limited)
 *
 * @param rl Rate limiter
 * @param client_ip Client IP address string (must be non-NULL)
 * @return true if allowed, false if rate limited
 */
bool ratelimit_allow(RateLimiter *rl, const char *client_ip);

/*
 * Get remaining tokens for client.
 * For adding X-RateLimit-Remaining header.
 *
 * @param rl Rate limiter
 * @param client_ip Client IP address string (must be non-NULL)
 * @return Number of remaining tokens (0 if rate limited)
 */
int ratelimit_remaining(RateLimiter *rl, const char *client_ip);

/*
 * Get seconds until bucket refills to capacity.
 * For adding X-RateLimit-Reset header.
 *
 * @param rl Rate limiter
 * @param client_ip Client IP address string (must be non-NULL)
 * @return Seconds until bucket refills (0 if unknown/full)
 */
int ratelimit_reset_seconds(RateLimiter *rl, const char *client_ip);

/*
 * Get burst size (max requests per window).
 * For adding X-RateLimit-Limit header.
 *
 * @param rl Rate limiter
 * @return Maximum requests allowed in burst
 */
int ratelimit_get_limit(RateLimiter *rl);

/*
 * Reset rate limiter state.
 * Clears all tracked clients (useful for testing).
 *
 * @param rl Rate limiter to reset
 */
void ratelimit_reset(RateLimiter *rl);

#endif /* CRM_HTTP_RATELIMIT_H */
