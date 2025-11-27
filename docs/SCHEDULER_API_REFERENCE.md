# Scheduler API Reference (NASA Rule 3 Compliant)

## Quick Start

```c
#include "core/scheduler.h"

// Get global scheduler instance
Scheduler *sched = scheduler_get_global();

// Initialize
scheduler_init(sched);

// Use scheduler
scheduler_run_after(sched, 1000, my_callback, user_data, NULL);

// Cleanup
scheduler_cleanup(sched);
```

## API Functions

### Initialization and Cleanup

#### `scheduler_get_global()`
```c
Scheduler *scheduler_get_global(void);
```
Returns a pointer to the global statically-allocated scheduler instance.

**Returns:** Pointer to global Scheduler (never NULL)

**Example:**
```c
Scheduler *sched = scheduler_get_global();
```

---

#### `scheduler_init()`
```c
CrmError scheduler_init(Scheduler *sched);
```
Initialize a scheduler instance. Does NOT use malloc.

**Parameters:**
- `sched`: Pointer to Scheduler (from scheduler_get_global() or static allocation)

**Returns:**
- `CRM_OK` on success
- `CRM_ERR_INVALID_ARG` if sched is NULL
- `CRM_ERR_IO_FAILED` if mutex initialization fails

**Example:**
```c
Scheduler *sched = scheduler_get_global();
CrmError err = scheduler_init(sched);
if (err != CRM_OK) {
    fprintf(stderr, "Init failed: %d\n", err);
    return 1;
}
```

---

#### `scheduler_cleanup()`
```c
void scheduler_cleanup(Scheduler *sched);
```
Cleanup scheduler resources. Does NOT use free. Safe to call multiple times.

**Parameters:**
- `sched`: Pointer to initialized Scheduler

**Note:** Automatically stops the background thread if running.

**Example:**
```c
scheduler_cleanup(sched);
```

---

### Job Scheduling

#### `scheduler_run_after()`
```c
CrmError scheduler_run_after(Scheduler *sched, uint32_t delay_ms,
                             SchedulerJobFn fn, void *user_data,
                             JobHandle *out_handle);
```
Schedule a one-shot job to run after a delay.

**Parameters:**
- `sched`: Initialized scheduler
- `delay_ms`: Delay in milliseconds before execution
- `fn`: Job callback function
- `user_data`: User data passed to callback
- `out_handle`: Optional output for job handle (can be NULL)

**Returns:**
- `CRM_OK` on success
- `CRM_ERR_INVALID_ARG` if sched or fn is NULL
- `CRM_ERR_OVERFLOW` if job queue is full

**Example:**
```c
static void my_job(void *data) {
    printf("Job executed: %s\n", (char *)data);
}

JobHandle handle;
CrmError err = scheduler_run_after(sched, 5000, my_job, "Hello", &handle);
```

---

#### `scheduler_run_every()`
```c
CrmError scheduler_run_every(Scheduler *sched, uint32_t interval_ms,
                             SchedulerJobFn fn, void *user_data,
                             JobHandle *out_handle);
```
Schedule a repeating job to run at a fixed interval.

**Parameters:**
- `sched`: Initialized scheduler
- `interval_ms`: Interval in milliseconds between executions
- `fn`: Job callback function
- `user_data`: User data passed to callback
- `out_handle`: Optional output for job handle (can be NULL)

**Returns:**
- `CRM_OK` on success
- `CRM_ERR_INVALID_ARG` if sched is NULL, fn is NULL, or interval_ms is 0
- `CRM_ERR_OVERFLOW` if job queue is full

**Example:**
```c
static void periodic_job(void *data) {
    printf("Periodic tick: %s\n", (char *)data);
}

JobHandle handle;
CrmError err = scheduler_run_every(sched, 1000, periodic_job, "Heartbeat", &handle);
```

---

#### `scheduler_cancel()`
```c
CrmError scheduler_cancel(Scheduler *sched, JobHandle handle);
```
Cancel a scheduled job.

**Parameters:**
- `sched`: Initialized scheduler
- `handle`: Job handle returned from scheduler_run_after() or scheduler_run_every()

**Returns:**
- `CRM_OK` on success
- `CRM_ERR_INVALID_ARG` if sched is NULL or handle is invalid
- `CRM_ERR_NOT_FOUND` if job is not active

**Example:**
```c
JobHandle handle;
scheduler_run_after(sched, 5000, my_job, "data", &handle);

// Cancel before it executes
CrmError err = scheduler_cancel(sched, handle);
```

---

### Execution Control

#### `scheduler_start()`
```c
CrmError scheduler_start(Scheduler *sched);
```
Start the scheduler background thread for automatic job execution.

**Parameters:**
- `sched`: Initialized scheduler

**Returns:**
- `CRM_OK` on success
- `CRM_ERR_INVALID_ARG` if sched is NULL or already running
- `CRM_ERR_IO_FAILED` if thread creation fails

**Example:**
```c
CrmError err = scheduler_start(sched);
if (err != CRM_OK) {
    fprintf(stderr, "Failed to start scheduler\n");
    return 1;
}
```

---

#### `scheduler_stop()`
```c
CrmError scheduler_stop(Scheduler *sched);
```
Stop the scheduler background thread. Blocks until thread exits.

**Parameters:**
- `sched`: Running scheduler

**Returns:**
- `CRM_OK` on success (or if already stopped)
- `CRM_ERR_INVALID_ARG` if sched is NULL
- `CRM_ERR_IO_FAILED` if thread join fails

**Note:** Called automatically by scheduler_cleanup().

**Example:**
```c
scheduler_stop(sched);
```

---

#### `scheduler_tick()`
```c
int scheduler_tick(Scheduler *sched);
```
Manually process due jobs. Use this for manual control instead of background thread.

**Parameters:**
- `sched`: Initialized scheduler

**Returns:**
- Number of jobs executed (0 or more)
- -1 on error

**Example:**
```c
// Main loop with manual ticking
while (running) {
    int executed = scheduler_tick(sched);
    usleep(10000);  // 10ms
}
```

---

## Types

### `SchedulerJobFn`
```c
typedef void (*SchedulerJobFn)(void *user_data);
```
Job callback function type.

**Parameters:**
- `user_data`: User data provided when scheduling

---

### `JobHandle`
```c
typedef int32_t JobHandle;
#define INVALID_JOB_HANDLE (-1)
```
Opaque handle for scheduled jobs, used for cancellation.

---

## Constants

```c
#define SCHEDULER_MAX_JOBS 64
```
Maximum number of concurrent scheduled jobs.

---

## Usage Patterns

### Pattern 1: Global Instance with Background Thread
```c
Scheduler *sched = scheduler_get_global();
scheduler_init(sched);

scheduler_run_every(sched, 1000, heartbeat, NULL, NULL);
scheduler_start(sched);

// ... application runs ...

scheduler_cleanup(sched);
```

### Pattern 2: Custom Static Instance
```c
static Scheduler my_sched;

scheduler_init(&my_sched);
scheduler_run_after(&my_sched, 500, task, data, NULL);
scheduler_start(&my_sched);

// ... application runs ...

scheduler_cleanup(&my_sched);
```

### Pattern 3: Manual Tick (No Background Thread)
```c
Scheduler *sched = scheduler_get_global();
scheduler_init(sched);

scheduler_run_every(sched, 100, check, NULL, NULL);

while (running) {
    scheduler_tick(sched);
    process_other_events();
}

scheduler_cleanup(sched);
```

---

## Thread Safety

- All public functions are thread-safe
- Jobs are executed with the scheduler mutex unlocked
- Safe to call scheduler functions from job callbacks
- Multiple schedulers can coexist (if using custom instances)

---

## Memory Management

- **NO malloc()** - Scheduler uses static allocation
- **NO free()** - Cleanup does not deallocate scheduler
- Jobs array is fixed-size (SCHEDULER_MAX_JOBS)
- NASA Rule 3 compliant

---

## Error Handling

All functions that can fail return `CrmError`:
```c
CrmError err = scheduler_init(sched);
if (err != CRM_OK) {
    // Handle error
}
```

Common error codes:
- `CRM_OK` - Success
- `CRM_ERR_INVALID_ARG` - NULL pointer or invalid argument
- `CRM_ERR_OVERFLOW` - Job queue full
- `CRM_ERR_NOT_FOUND` - Job not found (cancellation)
- `CRM_ERR_IO_FAILED` - System call failed (mutex, thread)
