/*
 * LifeCRM - Rate Limiter Tests
 *
 * Test token bucket rate limiting implementation.
 */

#define _POSIX_C_SOURCE 199309L

#include "http/ratelimit.h"
#include "util/log.h"
#include <stdio.h>
#include <assert.h>
#include <time.h>

static void test_basic_rate_limiting(void)
{
    printf("Test: Basic rate limiting...\n");

    RateLimiter *rl = NULL;
    CrmError err = ratelimit_create(&rl, 5, 10, 100);
    assert(err == CRM_OK);
    assert(rl != NULL);

    /* Should allow first request */
    bool allowed = ratelimit_allow(rl, "192.168.1.1");
    assert(allowed == true);
    printf("  ✓ First request allowed\n");

    /* Should track remaining tokens */
    int remaining = ratelimit_remaining(rl, "192.168.1.1");
    assert(remaining >= 8 && remaining <= 9); /* ~9 tokens left */
    printf("  ✓ Remaining tokens: %d\n", remaining);

    ratelimit_destroy(rl);
    printf("Test passed!\n\n");
}

static void test_burst_exhaustion(void)
{
    printf("Test: Burst exhaustion...\n");

    RateLimiter *rl = NULL;
    CrmError err = ratelimit_create(&rl, 1, 3, 100);
    assert(err == CRM_OK);

    const char *ip = "10.0.0.1";

    /* Consume all burst tokens */
    assert(ratelimit_allow(rl, ip) == true);
    assert(ratelimit_allow(rl, ip) == true);
    assert(ratelimit_allow(rl, ip) == true);
    printf("  ✓ Consumed 3 burst tokens\n");

    /* Should be rate limited now */
    bool allowed = ratelimit_allow(rl, ip);
    assert(allowed == false);
    printf("  ✓ 4th request rate limited\n");

    ratelimit_destroy(rl);
    printf("Test passed!\n\n");
}

static void test_per_ip_isolation(void)
{
    printf("Test: Per-IP isolation...\n");

    RateLimiter *rl = NULL;
    CrmError err = ratelimit_create(&rl, 1, 2, 100);
    assert(err == CRM_OK);

    /* IP1 uses its tokens */
    assert(ratelimit_allow(rl, "192.168.1.1") == true);
    assert(ratelimit_allow(rl, "192.168.1.1") == true);
    assert(ratelimit_allow(rl, "192.168.1.1") == false);
    printf("  ✓ IP1 rate limited after 2 requests\n");

    /* IP2 should have full burst */
    assert(ratelimit_allow(rl, "192.168.1.2") == true);
    assert(ratelimit_allow(rl, "192.168.1.2") == true);
    printf("  ✓ IP2 independent with full burst\n");

    ratelimit_destroy(rl);
    printf("Test passed!\n\n");
}

static void test_token_refill(void)
{
    printf("Test: Token refill over time...\n");

    RateLimiter *rl = NULL;
    CrmError err = ratelimit_create(&rl, 5, 2, 100);
    assert(err == CRM_OK);

    const char *ip = "10.0.0.5";

    /* Exhaust tokens */
    assert(ratelimit_allow(rl, ip) == true);
    assert(ratelimit_allow(rl, ip) == true);
    assert(ratelimit_allow(rl, ip) == false);
    printf("  ✓ Exhausted burst tokens\n");

    /* Wait for refill (5 tokens/sec = 1 token every 200ms) */
    struct timespec ts = {0, 300000000}; /* 300ms */
    nanosleep(&ts, NULL);

    /* Should allow one more request */
    assert(ratelimit_allow(rl, ip) == true);
    printf("  ✓ Token refilled after 300ms\n");

    ratelimit_destroy(rl);
    printf("Test passed!\n\n");
}

static void test_reset(void)
{
    printf("Test: Rate limiter reset...\n");

    RateLimiter *rl = NULL;
    CrmError err = ratelimit_create(&rl, 1, 2, 100);
    assert(err == CRM_OK);

    const char *ip = "10.0.0.10";

    /* Exhaust tokens */
    assert(ratelimit_allow(rl, ip) == true);
    assert(ratelimit_allow(rl, ip) == true);
    assert(ratelimit_allow(rl, ip) == false);
    printf("  ✓ Rate limited\n");

    /* Reset should restore burst */
    ratelimit_reset(rl);
    assert(ratelimit_allow(rl, ip) == true);
    assert(ratelimit_allow(rl, ip) == true);
    printf("  ✓ Full burst restored after reset\n");

    ratelimit_destroy(rl);
    printf("Test passed!\n\n");
}

static void test_invalid_params(void)
{
    printf("Test: Invalid parameters...\n");

    RateLimiter *rl = NULL;

    /* Invalid rate */
    assert(ratelimit_create(&rl, 0, 10, 100) == CRM_ERR_INVALID_ARG);
    assert(ratelimit_create(&rl, -5, 10, 100) == CRM_ERR_INVALID_ARG);
    printf("  ✓ Rejected invalid rate\n");

    /* Invalid burst */
    assert(ratelimit_create(&rl, 5, 0, 100) == CRM_ERR_INVALID_ARG);
    assert(ratelimit_create(&rl, 5, -10, 100) == CRM_ERR_INVALID_ARG);
    printf("  ✓ Rejected invalid burst\n");

    /* Invalid capacity */
    assert(ratelimit_create(&rl, 5, 10, 0) == CRM_ERR_INVALID_ARG);
    assert(ratelimit_create(&rl, 5, 10, -100) == CRM_ERR_INVALID_ARG);
    printf("  ✓ Rejected invalid capacity\n");

    /* NULL output pointer */
    assert(ratelimit_create(NULL, 5, 10, 100) == CRM_ERR_INVALID_ARG);
    printf("  ✓ Rejected NULL output pointer\n");

    /* NULL rate limiter should fail open (allow) */
    assert(ratelimit_allow(NULL, "1.2.3.4") == true);
    assert(ratelimit_allow(rl, NULL) == true);
    printf("  ✓ NULL rate limiter fails open\n");

    printf("Test passed!\n\n");
}

static void test_table_collision(void)
{
    printf("Test: Hash table collision handling...\n");

    /* Small table to force collisions */
    RateLimiter *rl = NULL;
    CrmError err = ratelimit_create(&rl, 10, 5, 4);
    assert(err == CRM_OK);

    /* Add multiple IPs to trigger collisions */
    assert(ratelimit_allow(rl, "192.168.1.1") == true);
    assert(ratelimit_allow(rl, "192.168.1.2") == true);
    assert(ratelimit_allow(rl, "192.168.1.3") == true);
    assert(ratelimit_allow(rl, "192.168.1.4") == true);
    printf("  ✓ Handled 4 IPs in 4-slot table\n");

    /* Each IP should maintain separate state */
    int remaining1 = ratelimit_remaining(rl, "192.168.1.1");
    int remaining2 = ratelimit_remaining(rl, "192.168.1.2");
    assert(remaining1 >= 4 && remaining1 <= 5);
    assert(remaining2 >= 4 && remaining2 <= 5);
    printf("  ✓ IPs maintain separate token counts\n");

    ratelimit_destroy(rl);
    printf("Test passed!\n\n");
}

int main(void)
{
    log_init(LOG_INFO);

    printf("=== Rate Limiter Tests ===\n\n");

    test_basic_rate_limiting();
    test_burst_exhaustion();
    test_per_ip_isolation();
    test_token_refill();
    test_reset();
    test_invalid_params();
    test_table_collision();

    printf("=== All tests passed! ===\n");
    return 0;
}
