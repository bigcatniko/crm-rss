#ifndef CRM_SCHEDULER_H
#define CRM_SCHEDULER_H

#include "core/error.h"
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#define SCHEDULER_MAX_JOBS 64

/* Job callback function type */
typedef void (*SchedulerJobFn)(void *user_data);

/* Job handle for cancellation */
typedef int32_t JobHandle;
#define INVALID_JOB_HANDLE (-1)

/* Opaque scheduler type */
typedef struct Scheduler Scheduler;

/* Initialize scheduler with pre-allocated memory (NASA Rule 3 compliant)
 * @param sched: Pre-allocated Scheduler structure
 * @return CRM_OK on success, error code otherwise
 */
CrmError scheduler_init(Scheduler *sched);

/* Cleanup scheduler state (does not free the scheduler itself)
 * @param sched: Scheduler to cleanup
 */
void scheduler_cleanup(Scheduler *sched);

/* Get global scheduler instance (statically allocated)
 * @return Pointer to global scheduler
 */
Scheduler *scheduler_get_global(void);

/* Schedule a one-shot job to run after delay_ms milliseconds */
CrmError scheduler_run_after(Scheduler *sched, uint32_t delay_ms,
                             SchedulerJobFn fn, void *user_data,
                             JobHandle *out_handle);

/* Schedule a repeating job to run every interval_ms milliseconds */
CrmError scheduler_run_every(Scheduler *sched, uint32_t interval_ms,
                             SchedulerJobFn fn, void *user_data,
                             JobHandle *out_handle);

/* Cancel a scheduled job */
CrmError scheduler_cancel(Scheduler *sched, JobHandle handle);

/* Process due jobs (call this from main loop or dedicated thread)
 * Returns number of jobs executed, or -1 on error */
int scheduler_tick(Scheduler *sched);

/* Start scheduler in background thread */
CrmError scheduler_start(Scheduler *sched);

/* Stop scheduler background thread */
CrmError scheduler_stop(Scheduler *sched);

#endif /* CRM_SCHEDULER_H */
