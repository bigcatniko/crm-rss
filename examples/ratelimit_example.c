/*
 * LifeCRM - Rate Limiter Usage Example
 *
 * Demonstrates how to integrate rate limiting into HTTP handlers.
 */

#define _POSIX_C_SOURCE 199309L

#include "http/ratelimit.h"
#include "util/log.h"
#include <stdio.h>
#include <time.h>

/* Simulated HTTP request handler */
static void handle_request(RateLimiter *rl, const char *client_ip, int request_num)
{
    printf("\n[Request %d from %s]\n", request_num, client_ip);

    /* Check rate limit before processing request */
    if (!ratelimit_allow(rl, client_ip)) {
        int remaining = ratelimit_remaining(rl, client_ip);
        printf("  Response: 429 Too Many Requests\n");
        printf("  X-RateLimit-Remaining: %d\n", remaining);
        return;
    }

    /* Process request normally */
    printf("  Response: 200 OK\n");
    int remaining = ratelimit_remaining(rl, client_ip);
    printf("  X-RateLimit-Remaining: %d\n", remaining);
}

int main(void)
{
    log_init(LOG_INFO);

    printf("=== Rate Limiter Usage Example ===\n\n");

    /* Create rate limiter: 5 requests/sec, burst of 10, track 100 IPs */
    RateLimiter *rl = NULL;
    CrmError err = ratelimit_create(&rl, 5, 10, 100);
    if (err != CRM_OK) {
        printf("Failed to create rate limiter: %d\n", err);
        return 1;
    }

    printf("Rate limiter created:\n");
    printf("  - Rate: 5 requests/second\n");
    printf("  - Burst: 10 requests\n");
    printf("  - Max clients: 100\n");

    /* Simulate multiple requests from same client */
    printf("\n--- Scenario 1: Burst handling ---\n");
    for (int i = 1; i <= 12; i++) {
        handle_request(rl, "192.168.1.100", i);
    }

    /* Simulate requests from different clients */
    printf("\n--- Scenario 2: Per-IP isolation ---\n");
    handle_request(rl, "10.0.0.1", 1);
    handle_request(rl, "10.0.0.1", 2);
    handle_request(rl, "10.0.0.2", 1); /* Different IP - full burst */
    handle_request(rl, "10.0.0.2", 2);

    /* Simulate token refill */
    printf("\n--- Scenario 3: Token refill ---\n");
    RateLimiter *rl2 = NULL;
    ratelimit_create(&rl2, 10, 2, 100); /* 10 req/sec, burst of 2 */

    handle_request(rl2, "172.16.0.1", 1);
    handle_request(rl2, "172.16.0.1", 2);
    handle_request(rl2, "172.16.0.1", 3); /* Should be rate limited */

    printf("  Waiting 200ms for token refill...\n");
    struct timespec ts = {0, 200000000}; /* 200ms = 2 tokens at 10/sec */
    nanosleep(&ts, NULL);

    handle_request(rl2, "172.16.0.1", 4); /* Should succeed */
    handle_request(rl2, "172.16.0.1", 5); /* Should succeed */
    handle_request(rl2, "172.16.0.1", 6); /* Should be rate limited again */

    /* Integration example */
    printf("\n--- Scenario 4: Real-world integration ---\n");
    printf("\nTypical HTTP handler integration:\n\n");
    printf("CrmError handle_http_request(HttpRequest *req, HttpResponse *res) {\n");
    printf("    const char *client_ip = get_client_ip(req);\n");
    printf("    \n");
    printf("    /* Check rate limit */\n");
    printf("    if (!ratelimit_allow(global_rate_limiter, client_ip)) {\n");
    printf("        int remaining = ratelimit_remaining(global_rate_limiter, client_ip);\n");
    printf("        response_set_status(res, 429);\n");
    printf("        response_add_header(res, \"X-RateLimit-Remaining\", \"0\");\n");
    printf("        response_add_header(res, \"Retry-After\", \"1\");\n");
    printf("        response_write(res, \"Too Many Requests\");\n");
    printf("        return CRM_OK;\n");
    printf("    }\n");
    printf("    \n");
    printf("    /* Add rate limit headers */\n");
    printf("    int remaining = ratelimit_remaining(global_rate_limiter, client_ip);\n");
    printf("    char buf[32];\n");
    printf("    snprintf(buf, sizeof(buf), \"%%d\", remaining);\n");
    printf("    response_add_header(res, \"X-RateLimit-Remaining\", buf);\n");
    printf("    \n");
    printf("    /* Process request normally */\n");
    printf("    return handle_actual_request(req, res);\n");
    printf("}\n");

    /* Cleanup */
    ratelimit_destroy(rl);
    ratelimit_destroy(rl2);

    printf("\n=== Example complete ===\n");
    return 0;
}
