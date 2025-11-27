#ifndef CRM_CORE_ERROR_H
#define CRM_CORE_ERROR_H

/*
 * LifeCRM - Error Handling
 *
 * NASA Rule 7: Check all return values.
 * All fallible functions return CrmError. Output via pointer params.
 */

#include <stdio.h>
#include <stdlib.h>

typedef enum {
    CRM_OK = 0,
    CRM_ERR_INVALID_ARG,
    CRM_ERR_NOT_FOUND,
    CRM_ERR_ALREADY_EXISTS,
    CRM_ERR_DB_FAILED,
    CRM_ERR_ALLOC_FAILED,
    CRM_ERR_IO_FAILED,
    CRM_ERR_PARSE_FAILED,
    CRM_ERR_NETWORK,
    CRM_ERR_TIMEOUT,
    CRM_ERR_OVERFLOW,
    CRM_ERR_BUFFER_TOO_SMALL,
    CRM_ERR_INTERNAL,
    CRM_ERR_SHUTDOWN,       /* Thread/queue shutdown in progress */
    CRM_ERR_POOL_EXHAUSTED, /* Connection/resource pool exhausted */
    CRM_ERR_CRYPTO,         /* Cryptographic operation failed */
    CRM_ERR_AUTH_FAILED,    /* Authentication failed */
} CrmError;

/* Error to string for logging */
const char *crm_error_str(CrmError err);

/*
 * CRM_CHECK - Propagate errors up the call stack
 * NASA Rule 7 compliance: never ignore return values
 */
#define CRM_CHECK(expr) do { \
    CrmError _crm_err = (expr); \
    if (_crm_err != CRM_OK) { \
        fprintf(stderr, "[ERROR] %s:%d: %s returned %s\n", \
                __FILE__, __LINE__, #expr, crm_error_str(_crm_err)); \
        return _crm_err; \
    } \
} while(0)

/*
 * CRM_CHECK_NULL - Check pointer is non-null
 */
#define CRM_CHECK_NULL(ptr) do { \
    if ((ptr) == NULL) { \
        fprintf(stderr, "[ERROR] %s:%d: %s is NULL\n", \
                __FILE__, __LINE__, #ptr); \
        return CRM_ERR_INVALID_ARG; \
    } \
} while(0)

/*
 * CRM_ASSERT - Runtime assertion (disabled in release)
 * NASA Rule 5: High assertion density
 */
#ifdef NDEBUG
#define CRM_ASSERT(cond) ((void)0)
#else
#define CRM_ASSERT(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "[FATAL] %s:%d: assertion failed: %s\n", \
                __FILE__, __LINE__, #cond); \
        abort(); \
    } \
} while(0)
#endif

/*
 * CRM_STATIC_ASSERT - Compile-time assertion
 */
#define CRM_STATIC_ASSERT(cond, msg) \
    typedef char static_assert_##msg[(cond) ? 1 : -1]

#endif /* CRM_CORE_ERROR_H */
