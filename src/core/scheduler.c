#define _DEFAULT_SOURCE
#include "core/scheduler.h"
#include "core/error.h"
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <stdbool.h>
#include <unistd.h>
#include <assert.h>

typedef struct {
    bool active;
    bool repeating;
    uint64_t next_run_ms;
    uint32_t interval_ms;
    SchedulerJobFn fn;
    void *user_data;
} SchedulerJob;

struct Scheduler {
    SchedulerJob jobs[SCHEDULER_MAX_JOBS];
    size_t job_count;
    bool running;
    bool stop_requested;
    bool initialized;
    pthread_t thread;
    pthread_mutex_t mutex;
};

static Scheduler g_scheduler;

static uint64_t get_monotonic_ms(void) {
    struct timespec ts;
    int ret = clock_gettime(CLOCK_MONOTONIC, &ts);
    assert(ret == 0);
    (void)ret;

    uint64_t ms = (uint64_t)ts.tv_sec * 1000ULL;
    ms += (uint64_t)ts.tv_nsec / 1000000ULL;
    return ms;
}

static int find_free_slot(Scheduler *sched) {
    assert(sched != NULL);

    for (size_t i = 0; i < SCHEDULER_MAX_JOBS; i++) {
        if (!sched->jobs[i].active) {
            return (int)i;
        }
    }
    return -1;
}

static int execute_due_jobs(Scheduler *sched) {
    assert(sched != NULL);

    uint64_t now_ms = get_monotonic_ms();
    int executed = 0;

    for (size_t i = 0; i < SCHEDULER_MAX_JOBS; i++) {
        SchedulerJob *job = &sched->jobs[i];

        if (!job->active) {
            continue;
        }

        if (job->next_run_ms <= now_ms) {
            SchedulerJobFn fn = job->fn;
            void *user_data = job->user_data;
            bool repeating = job->repeating;
            uint32_t interval = job->interval_ms;

            if (repeating) {
                job->next_run_ms = now_ms + interval;
            } else {
                job->active = false;
                sched->job_count--;
            }

            pthread_mutex_unlock(&sched->mutex);
            fn(user_data);
            pthread_mutex_lock(&sched->mutex);

            executed++;
        }
    }

    return executed;
}

static void *scheduler_thread_fn(void *arg) {
    assert(arg != NULL);

    Scheduler *sched = (Scheduler *)arg;

    const size_t MAX_SCHEDULER_ITERATIONS = 1000000000UL;

    for (size_t iter = 0; iter < MAX_SCHEDULER_ITERATIONS; iter++) {
        pthread_mutex_lock(&sched->mutex);

        if (sched->stop_requested) {
            pthread_mutex_unlock(&sched->mutex);
            break;
        }

        (void)execute_due_jobs(sched);
        pthread_mutex_unlock(&sched->mutex);

        usleep(10000);
    }

    return NULL;
}

Scheduler *scheduler_get_global(void) {
    return &g_scheduler;
}

CrmError scheduler_init(Scheduler *sched) {
    if (sched == NULL) {
        return CRM_ERR_INVALID_ARG;
    }

    memset(sched, 0, sizeof(Scheduler));

    int ret = pthread_mutex_init(&sched->mutex, NULL);
    if (ret != 0) {
        return CRM_ERR_IO_FAILED;
    }

    sched->initialized = true;
    return CRM_OK;
}

void scheduler_cleanup(Scheduler *sched) {
    if (sched == NULL || !sched->initialized) {
        return;
    }

    if (sched->running) {
        (void)scheduler_stop(sched);
    }

    pthread_mutex_destroy(&sched->mutex);

    sched->initialized = false;
}

CrmError scheduler_run_after(Scheduler *sched, uint32_t delay_ms,
                             SchedulerJobFn fn, void *user_data,
                             JobHandle *out_handle) {
    if (sched == NULL || fn == NULL) {
        return CRM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&sched->mutex);

    if (sched->job_count >= SCHEDULER_MAX_JOBS) {
        pthread_mutex_unlock(&sched->mutex);
        return CRM_ERR_OVERFLOW;
    }

    int slot = find_free_slot(sched);
    if (slot < 0) {
        pthread_mutex_unlock(&sched->mutex);
        return CRM_ERR_OVERFLOW;
    }

    uint64_t now_ms = get_monotonic_ms();

    SchedulerJob *job = &sched->jobs[slot];
    job->active = true;
    job->repeating = false;
    job->next_run_ms = now_ms + delay_ms;
    job->interval_ms = 0;
    job->fn = fn;
    job->user_data = user_data;

    sched->job_count++;

    if (out_handle != NULL) {
        *out_handle = (JobHandle)slot;
    }

    pthread_mutex_unlock(&sched->mutex);
    return CRM_OK;
}

CrmError scheduler_run_every(Scheduler *sched, uint32_t interval_ms,
                             SchedulerJobFn fn, void *user_data,
                             JobHandle *out_handle) {
    if (sched == NULL || fn == NULL || interval_ms == 0) {
        return CRM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&sched->mutex);

    if (sched->job_count >= SCHEDULER_MAX_JOBS) {
        pthread_mutex_unlock(&sched->mutex);
        return CRM_ERR_OVERFLOW;
    }

    int slot = find_free_slot(sched);
    if (slot < 0) {
        pthread_mutex_unlock(&sched->mutex);
        return CRM_ERR_OVERFLOW;
    }

    uint64_t now_ms = get_monotonic_ms();

    SchedulerJob *job = &sched->jobs[slot];
    job->active = true;
    job->repeating = true;
    job->next_run_ms = now_ms + interval_ms;
    job->interval_ms = interval_ms;
    job->fn = fn;
    job->user_data = user_data;

    sched->job_count++;

    if (out_handle != NULL) {
        *out_handle = (JobHandle)slot;
    }

    pthread_mutex_unlock(&sched->mutex);
    return CRM_OK;
}

CrmError scheduler_cancel(Scheduler *sched, JobHandle handle) {
    if (sched == NULL) {
        return CRM_ERR_INVALID_ARG;
    }

    if (handle < 0 || handle >= SCHEDULER_MAX_JOBS) {
        return CRM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&sched->mutex);

    SchedulerJob *job = &sched->jobs[handle];
    if (!job->active) {
        pthread_mutex_unlock(&sched->mutex);
        return CRM_ERR_NOT_FOUND;
    }

    job->active = false;
    sched->job_count--;

    pthread_mutex_unlock(&sched->mutex);
    return CRM_OK;
}

int scheduler_tick(Scheduler *sched) {
    if (sched == NULL) {
        return -1;
    }

    pthread_mutex_lock(&sched->mutex);
    int executed = execute_due_jobs(sched);
    pthread_mutex_unlock(&sched->mutex);

    return executed;
}

CrmError scheduler_start(Scheduler *sched) {
    if (sched == NULL) {
        return CRM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&sched->mutex);

    if (sched->running) {
        pthread_mutex_unlock(&sched->mutex);
        return CRM_ERR_INVALID_ARG;
    }

    sched->stop_requested = false;
    sched->running = true;

    int ret = pthread_create(&sched->thread, NULL, scheduler_thread_fn, sched);
    if (ret != 0) {
        sched->running = false;
        pthread_mutex_unlock(&sched->mutex);
        return CRM_ERR_IO_FAILED;
    }

    pthread_mutex_unlock(&sched->mutex);
    return CRM_OK;
}

CrmError scheduler_stop(Scheduler *sched) {
    if (sched == NULL) {
        return CRM_ERR_INVALID_ARG;
    }

    pthread_mutex_lock(&sched->mutex);

    if (!sched->running) {
        pthread_mutex_unlock(&sched->mutex);
        return CRM_OK;
    }

    sched->stop_requested = true;
    pthread_mutex_unlock(&sched->mutex);

    int ret = pthread_join(sched->thread, NULL);
    if (ret != 0) {
        return CRM_ERR_IO_FAILED;
    }

    pthread_mutex_lock(&sched->mutex);
    sched->running = false;
    pthread_mutex_unlock(&sched->mutex);

    return CRM_OK;
}
