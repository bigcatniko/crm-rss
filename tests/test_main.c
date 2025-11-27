/*
 * LifeCRM - Test Runner
 *
 * Minimal test framework. Run with: make test
 */

#include <stdio.h>
#include <string.h>
#include "core/error.h"
#include "core/arena.h"

/* Test counters */
static int tests_run = 0;
static int tests_passed = 0;
static int tests_failed = 0;

/* Test macros */
#define TEST(name) static void test_##name(void)
#define RUN_TEST(name) do { \
    printf("  %s...", #name); \
    tests_run++; \
    test_##name(); \
    tests_passed++; \
    printf(" OK\n"); \
} while(0)

#define ASSERT(cond) do { \
    if (!(cond)) { \
        printf(" FAILED\n"); \
        printf("    Assertion failed: %s\n", #cond); \
        printf("    At %s:%d\n", __FILE__, __LINE__); \
        tests_failed++; \
        return; \
    } \
} while(0)

#define ASSERT_EQ(a, b) ASSERT((a) == (b))
#define ASSERT_NE(a, b) ASSERT((a) != (b))
#define ASSERT_STR_EQ(a, b) ASSERT(strcmp((a), (b)) == 0)

/* =========================== */
/* Arena Tests                 */
/* =========================== */

TEST(arena_init)
{
    Arena arena;
    uint8_t buffer[1024];

    CrmError err = arena_init(&arena, buffer, sizeof(buffer));
    ASSERT_EQ(err, CRM_OK);
    ASSERT_EQ(arena.size, sizeof(buffer));
    ASSERT_EQ(arena.offset, 0);
}

TEST(arena_alloc_basic)
{
    Arena arena;
    uint8_t buffer[1024];

    ASSERT_EQ(arena_init(&arena, buffer, sizeof(buffer)), CRM_OK);

    void *ptr = arena_alloc(&arena, 100, 8);
    ASSERT_NE(ptr, NULL);
    ASSERT(arena.offset >= 100);
}

TEST(arena_alloc_alignment)
{
    Arena arena;
    uint8_t buffer[1024];

    ASSERT_EQ(arena_init(&arena, buffer, sizeof(buffer)), CRM_OK);

    /* Allocate 1 byte */
    void *ptr1 = arena_alloc(&arena, 1, 1);
    ASSERT_NE(ptr1, NULL);

    /* Next allocation should be aligned to 16 */
    void *ptr2 = arena_alloc(&arena, 32, 16);
    ASSERT_NE(ptr2, NULL);
    ASSERT_EQ((size_t)ptr2 % 16, 0);
}

TEST(arena_alloc_exhaustion)
{
    Arena arena;
    uint8_t buffer[256];

    ASSERT_EQ(arena_init(&arena, buffer, sizeof(buffer)), CRM_OK);

    /* Allocate most of buffer */
    void *ptr1 = arena_alloc(&arena, 200, 8);
    ASSERT_NE(ptr1, NULL);

    /* This should fail */
    void *ptr2 = arena_alloc(&arena, 100, 8);
    ASSERT_EQ(ptr2, NULL);
}

TEST(arena_reset)
{
    Arena arena;
    uint8_t buffer[1024];

    ASSERT_EQ(arena_init(&arena, buffer, sizeof(buffer)), CRM_OK);

    arena_alloc(&arena, 500, 8);
    ASSERT(arena.offset > 0);

    arena_reset(&arena);
    ASSERT_EQ(arena.offset, 0);

    /* Can allocate again after reset */
    void *ptr = arena_alloc(&arena, 500, 8);
    ASSERT_NE(ptr, NULL);
}

TEST(arena_remaining)
{
    Arena arena;
    uint8_t buffer[1024];

    ASSERT_EQ(arena_init(&arena, buffer, sizeof(buffer)), CRM_OK);
    ASSERT_EQ(arena_remaining(&arena), sizeof(buffer));

    arena_alloc(&arena, 100, 8);
    ASSERT(arena_remaining(&arena) < sizeof(buffer));
}

/* =========================== */
/* Error Tests                 */
/* =========================== */

TEST(error_strings)
{
    ASSERT_STR_EQ(crm_error_str(CRM_OK), "OK");
    ASSERT_STR_EQ(crm_error_str(CRM_ERR_NOT_FOUND), "NOT_FOUND");
    ASSERT_STR_EQ(crm_error_str(CRM_ERR_INVALID_ARG), "INVALID_ARG");
}

/* =========================== */
/* Main                        */
/* =========================== */

int main(void)
{
    printf("LifeCRM Test Suite\n");
    printf("==================\n\n");

    printf("Arena tests:\n");
    RUN_TEST(arena_init);
    RUN_TEST(arena_alloc_basic);
    RUN_TEST(arena_alloc_alignment);
    RUN_TEST(arena_alloc_exhaustion);
    RUN_TEST(arena_reset);
    RUN_TEST(arena_remaining);

    printf("\nError tests:\n");
    RUN_TEST(error_strings);

    printf("\n==================\n");
    printf("Tests run: %d\n", tests_run);
    printf("Passed: %d\n", tests_passed);
    printf("Failed: %d\n", tests_failed);

    return tests_failed > 0 ? 1 : 0;
}
