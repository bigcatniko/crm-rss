/*
 * LifeCRM - Rate Limiting Implementation
 *
 * Token bucket algorithm with hash table for per-IP tracking.
 * - O(1) lookup/update via open addressing
 * - Bounded linear probing for collision resolution
 * - Thread-safe with mutex when CRM_THREADING_ENABLED
 * - No dynamic allocation after init (NASA Rule 3)
 */

#include "ratelimit.h"
#include "util/hash.h"
#include "util/log.h"
#include "config.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>

#if CRM_THREADING_ENABLED
#include <pthread.h>
#endif

/* NASA Rule 2: Fixed bounds for probing */
#define MAX_PROBE_DISTANCE 8

/* Token bucket for one client */
typedef struct {
    char ip[64];           /* Client IP string */
    double tokens;         /* Current tokens (fractional) */
    int64_t last_refill;   /* Last refill timestamp (microseconds) */
    bool active;           /* Slot in use */
} TokenBucket;

/* Rate limiter structure */
struct RateLimiter {
    TokenBucket *buckets;  /* Hash table of buckets */
    int capacity;          /* max_clients (table size) */
    int rate;              /* tokens/second */
    int burst;             /* max tokens */
#if CRM_THREADING_ENABLED
    pthread_mutex_t lock;
#endif
};

/*
 * Get current time in microseconds.
 * Used for precise token refill calculations.
 */
static int64_t get_time_usec(void)
{
    struct timeval tv;
    if (gettimeofday(&tv, NULL) != 0) {
        return 0;
    }
    return (int64_t)tv.tv_sec * 1000000LL + (int64_t)tv.tv_usec;
}

/*
 * Find bucket for IP address, or create new one.
 * Uses FNV-1a hash with linear probing.
 *
 * @param rl Rate limiter
 * @param client_ip IP address to lookup
 * @return Pointer to bucket, or NULL if table full
 */
static TokenBucket *find_or_create_bucket(RateLimiter *rl, const char *client_ip)
{
    CRM_ASSERT(rl != NULL);
    CRM_ASSERT(client_ip != NULL);
    CRM_ASSERT(rl->buckets != NULL);

    uint64_t hash = hash_fnv1a(client_ip);
    size_t index = hash_to_index(hash, (size_t)rl->capacity);

    /* Linear probing with bounded search (NASA Rule 2) */
    for (int i = 0; i < MAX_PROBE_DISTANCE; i++) {
        size_t probe_index = (index + (size_t)i) % (size_t)rl->capacity;
        TokenBucket *bucket = &rl->buckets[probe_index];

        /* Found existing bucket */
        if (bucket->active && strcmp(bucket->ip, client_ip) == 0) {
            return bucket;
        }

        /* Found empty slot - create new bucket */
        if (!bucket->active) {
            bucket->active = true;
            strncpy(bucket->ip, client_ip, sizeof(bucket->ip) - 1);
            bucket->ip[sizeof(bucket->ip) - 1] = '\0';
            bucket->tokens = (double)rl->burst; /* Start with full bucket */
            bucket->last_refill = get_time_usec();
            return bucket;
        }
    }

    /* Table full or too many collisions */
    log_warn("Rate limiter table full for IP: %s", client_ip);
    return NULL;
}

/*
 * Refill tokens based on elapsed time.
 *
 * @param bucket Bucket to refill
 * @param rate Tokens per second
 * @param burst Maximum tokens
 */
static void refill_tokens(TokenBucket *bucket, int rate, int burst)
{
    CRM_ASSERT(bucket != NULL);
    CRM_ASSERT(rate > 0);
    CRM_ASSERT(burst > 0);

    int64_t now = get_time_usec();
    int64_t elapsed = now - bucket->last_refill;

    /* Avoid negative elapsed time (clock skew) */
    if (elapsed < 0) {
        bucket->last_refill = now;
        return;
    }

    /* Calculate tokens to add: (elapsed_seconds * rate) */
    double elapsed_sec = (double)elapsed / 1000000.0;
    double new_tokens = elapsed_sec * (double)rate;

    bucket->tokens += new_tokens;

    /* Cap at burst size */
    if (bucket->tokens > (double)burst) {
        bucket->tokens = (double)burst;
    }

    bucket->last_refill = now;
}

/*
 * Acquire lock if threading enabled.
 */
static inline void lock_acquire(RateLimiter *rl)
{
#if CRM_THREADING_ENABLED
    pthread_mutex_lock(&rl->lock);
#else
    (void)rl; /* Unused */
#endif
}

/*
 * Release lock if threading enabled.
 */
static inline void lock_release(RateLimiter *rl)
{
#if CRM_THREADING_ENABLED
    pthread_mutex_unlock(&rl->lock);
#else
    (void)rl; /* Unused */
#endif
}

/* Public API implementations */

CrmError ratelimit_create(RateLimiter **out, int requests_per_second,
                          int burst_size, int max_clients)
{
    CRM_CHECK_NULL(out);

    if (requests_per_second <= 0 || burst_size <= 0 || max_clients <= 0) {
        log_error("Invalid rate limiter params: rate=%d, burst=%d, max=%d",
                  requests_per_second, burst_size, max_clients);
        return CRM_ERR_INVALID_ARG;
    }

    /* Allocate rate limiter structure */
    RateLimiter *rl = calloc(1, sizeof(RateLimiter));
    if (rl == NULL) {
        log_error("Failed to allocate RateLimiter");
        return CRM_ERR_ALLOC_FAILED;
    }

    /* Allocate bucket array (NASA Rule 3: pre-allocate all memory) */
    rl->buckets = calloc((size_t)max_clients, sizeof(TokenBucket));
    if (rl->buckets == NULL) {
        log_error("Failed to allocate bucket array");
        free(rl);
        return CRM_ERR_ALLOC_FAILED;
    }

    rl->capacity = max_clients;
    rl->rate = requests_per_second;
    rl->burst = burst_size;

#if CRM_THREADING_ENABLED
    /* Initialize mutex */
    if (pthread_mutex_init(&rl->lock, NULL) != 0) {
        log_error("Failed to initialize rate limiter mutex");
        free(rl->buckets);
        free(rl);
        return CRM_ERR_INTERNAL;
    }
#endif

    *out = rl;
    log_info("Rate limiter created: %d req/s, burst=%d, max_clients=%d",
             requests_per_second, burst_size, max_clients);
    return CRM_OK;
}

void ratelimit_destroy(RateLimiter *rl)
{
    if (rl == NULL) {
        return;
    }

#if CRM_THREADING_ENABLED
    pthread_mutex_destroy(&rl->lock);
#endif

    free(rl->buckets);
    free(rl);
}

bool ratelimit_allow(RateLimiter *rl, const char *client_ip)
{
    if (rl == NULL || client_ip == NULL) {
        /* Fail open: allow request if rate limiter not configured */
        return true;
    }

    lock_acquire(rl);

    TokenBucket *bucket = find_or_create_bucket(rl, client_ip);
    if (bucket == NULL) {
        /* Table full - fail closed (deny request) for security */
        lock_release(rl);
        return false;
    }

    refill_tokens(bucket, rl->rate, rl->burst);

    /* Check if we have at least 1 token */
    if (bucket->tokens >= 1.0) {
        bucket->tokens -= 1.0;
        lock_release(rl);
        return true;
    }

    /* Rate limited */
    lock_release(rl);
    log_debug("Rate limited IP: %s (tokens=%.2f)", client_ip, bucket->tokens);
    return false;
}

int ratelimit_remaining(RateLimiter *rl, const char *client_ip)
{
    if (rl == NULL || client_ip == NULL) {
        return 0;
    }

    lock_acquire(rl);

    TokenBucket *bucket = find_or_create_bucket(rl, client_ip);
    if (bucket == NULL) {
        lock_release(rl);
        return 0;
    }

    refill_tokens(bucket, rl->rate, rl->burst);

    int remaining = (int)bucket->tokens;
    if (remaining < 0) {
        remaining = 0;
    }

    lock_release(rl);
    return remaining;
}

int ratelimit_reset_seconds(RateLimiter *rl, const char *client_ip)
{
    CRM_ASSERT(rl != NULL);
    CRM_ASSERT(client_ip != NULL);

    if (rl == NULL || client_ip == NULL) {
        return 0;
    }

    lock_acquire(rl);

    TokenBucket *bucket = find_or_create_bucket(rl, client_ip);
    if (bucket == NULL) {
        lock_release(rl);
        return 0;
    }

    refill_tokens(bucket, rl->rate, rl->burst);

    /* If bucket is full or has enough tokens, no reset needed */
    if (bucket->tokens >= (double)rl->burst) {
        lock_release(rl);
        return 0;
    }

    /* Calculate seconds until bucket refills to capacity */
    double tokens_needed = (double)rl->burst - bucket->tokens;
    int seconds = (int)(tokens_needed / (double)rl->rate);

    /* Add 1 to round up */
    if (seconds * rl->rate < (int)tokens_needed) {
        seconds++;
    }

    lock_release(rl);
    return seconds;
}

int ratelimit_get_limit(RateLimiter *rl)
{
    CRM_ASSERT(rl != NULL);

    if (rl == NULL) {
        return 0;
    }

    return rl->burst;
}

void ratelimit_reset(RateLimiter *rl)
{
    if (rl == NULL) {
        return;
    }

    lock_acquire(rl);

    /* Clear all buckets (NASA Rule 2: bounded loop) */
    for (int i = 0; i < rl->capacity; i++) {
        rl->buckets[i].active = false;
        rl->buckets[i].tokens = 0.0;
        rl->buckets[i].last_refill = 0;
        rl->buckets[i].ip[0] = '\0';
    }

    lock_release(rl);
    log_info("Rate limiter reset");
}
