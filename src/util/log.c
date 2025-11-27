
#include "util/log.h"
#include "core/error.h"

#include <stdio.h>
#include <stdarg.h>
#include <time.h>
#include <stdlib.h>
#include <pthread.h>


static LogLevel g_log_level = LOG_INFO;


static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;

static const char *const LEVEL_NAMES[] = {
    "ERROR",
    "WARN",
    "INFO",
    "DEBUG"
};

#define LEVEL_COUNT 4

void log_init(LogLevel level)
{
    CRM_ASSERT(level >= LOG_ERROR);
    CRM_ASSERT(level <= LOG_DEBUG);

    g_log_level = level;
}

static const char *format_timestamp(char *buf, size_t buf_size)
{
    CRM_ASSERT(buf != NULL);
    CRM_ASSERT(buf_size >= 20);

    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);

    if (tm_info == NULL) {
        buf[0] = '\0';
        return buf;
    }

    size_t written = strftime(buf, buf_size, "%Y-%m-%d %H:%M:%S", tm_info);
    if (written == 0) {
        buf[0] = '\0';
    }

    return buf;
}

void log_msg(LogLevel level, const char *file, int line, const char *fmt, ...)
{
    CRM_ASSERT(file != NULL);
    CRM_ASSERT(fmt != NULL);
    CRM_ASSERT(level >= LOG_ERROR && level <= LOG_DEBUG);


    if (level > g_log_level) {
        return;
    }


    (void)pthread_mutex_lock(&g_log_mutex);


    char timestamp[32];
    format_timestamp(timestamp, sizeof(timestamp));


    pthread_t tid = pthread_self();
    unsigned long tid_num = (unsigned long)tid;


    const char *level_name = "UNKNOWN";
    if (level >= 0 && level < LEVEL_COUNT) {
        level_name = LEVEL_NAMES[level];
    }


    (void)fprintf(stderr, "[%s] [T%04lx] [%-5s] %s:%d: ",
                  timestamp, tid_num & 0xFFFF, level_name, file, line);


    va_list args;
    va_start(args, fmt);
    (void)vfprintf(stderr, fmt, args);
    va_end(args);


    (void)fputc('\n', stderr);
    (void)fflush(stderr);


    (void)pthread_mutex_unlock(&g_log_mutex);
}

void log_fatal(const char *file, int line, const char *fmt, ...)
{
    CRM_ASSERT(file != NULL);
    CRM_ASSERT(fmt != NULL);


    (void)pthread_mutex_lock(&g_log_mutex);


    char timestamp[32];
    format_timestamp(timestamp, sizeof(timestamp));


    pthread_t tid = pthread_self();
    unsigned long tid_num = (unsigned long)tid;


    (void)fprintf(stderr, "[%s] [T%04lx] [FATAL] %s:%d: ",
                  timestamp, tid_num & 0xFFFF, file, line);


    va_list args;
    va_start(args, fmt);
    (void)vfprintf(stderr, fmt, args);
    va_end(args);

    (void)fputc('\n', stderr);
    (void)fflush(stderr);


    (void)pthread_mutex_unlock(&g_log_mutex);

    abort();
}
