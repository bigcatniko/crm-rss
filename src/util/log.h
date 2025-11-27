#ifndef CRM_UTIL_LOG_H
#define CRM_UTIL_LOG_H

/*
 * LifeCRM - Logging Utilities
 *
 * Structured logging with levels and timestamps.
 * Thread-safe (uses stderr which is thread-safe).
 */

#include "config.h"

/* Log levels */
typedef enum {
    LOG_ERROR = 0,
    LOG_WARN = 1,
    LOG_INFO = 2,
    LOG_DEBUG = 3,
} LogLevel;

/*
 * Initialize logging.
 * Sets global log level from CRM_LOG_LEVEL or argument.
 */
void log_init(LogLevel level);

/*
 * Log message at specified level.
 * Format string follows printf conventions.
 */
void log_msg(LogLevel level, const char *file, int line, const char *fmt, ...);

/* Convenience macros with file/line info */
#define log_error(...) log_msg(LOG_ERROR, __FILE__, __LINE__, __VA_ARGS__)
#define log_warn(...)  log_msg(LOG_WARN,  __FILE__, __LINE__, __VA_ARGS__)
#define log_info(...)  log_msg(LOG_INFO,  __FILE__, __LINE__, __VA_ARGS__)

#ifdef DEBUG
#define log_debug(...) log_msg(LOG_DEBUG, __FILE__, __LINE__, __VA_ARGS__)
#else
#define log_debug(...) ((void)0)
#endif

/*
 * Log fatal error and abort.
 * Use for unrecoverable errors.
 */
void log_fatal(const char *file, int line, const char *fmt, ...) __attribute__((noreturn));

#endif /* CRM_UTIL_LOG_H */
