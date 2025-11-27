/*
 * Scheduler Example - NASA Rule 3 Compliant
 * Demonstrates static allocation usage for the scheduler
 */

#include "core/scheduler.h"
#include "core/error.h"
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>

/* Example job callback */
static void example_job(void *user_data) {
    const char *msg = (const char *)user_data;
    printf("Job executed: %s\n", msg);
}

/* Example: Using global scheduler instance */
static int example_global_scheduler(void) {
    printf("\n=== Example 1: Global Scheduler Instance ===\n");

    /* Get global scheduler instance (statically allocated) */
    Scheduler *sched = scheduler_get_global();

    /* Initialize scheduler (no malloc) */
    CrmError err = scheduler_init(sched);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to initialize scheduler: %d\n", err);
        return 1;
    }

    /* Schedule a one-shot job */
    JobHandle handle;
    err = scheduler_run_after(sched, 500, example_job, "One-shot job", &handle);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to schedule job: %d\n", err);
        scheduler_cleanup(sched);
        return 1;
    }

    /* Start background thread */
    err = scheduler_start(sched);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to start scheduler: %d\n", err);
        scheduler_cleanup(sched);
        return 1;
    }

    printf("Scheduler started, waiting for job to execute...\n");

    /* Let it run for 1 second */
    sleep(1);

    /* Cleanup (automatically stops thread) */
    scheduler_cleanup(sched);
    printf("Scheduler cleaned up\n");

    return 0;
}

/* Example: Using custom static scheduler */
static int example_custom_static_scheduler(void) {
    printf("\n=== Example 2: Custom Static Scheduler ===\n");

    /* Static scheduler allocation (no malloc) */
    static Scheduler custom_sched;

    /* Initialize scheduler */
    CrmError err = scheduler_init(&custom_sched);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to initialize scheduler: %d\n", err);
        return 1;
    }

    /* Schedule repeating job */
    JobHandle handle;
    err = scheduler_run_every(&custom_sched, 200, example_job, "Repeating job", &handle);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to schedule repeating job: %d\n", err);
        scheduler_cleanup(&custom_sched);
        return 1;
    }

    /* Start background thread */
    err = scheduler_start(&custom_sched);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to start scheduler: %d\n", err);
        scheduler_cleanup(&custom_sched);
        return 1;
    }

    printf("Scheduler started with repeating job (every 200ms)...\n");

    /* Let it run for 1 second (should execute ~5 times) */
    sleep(1);

    /* Cancel the job */
    err = scheduler_cancel(&custom_sched, handle);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to cancel job: %d\n", err);
    } else {
        printf("Job cancelled\n");
    }

    /* Cleanup */
    scheduler_cleanup(&custom_sched);
    printf("Scheduler cleaned up\n");

    return 0;
}

/* Example: Manual tick (no background thread) */
static int example_manual_tick(void) {
    printf("\n=== Example 3: Manual Tick (No Background Thread) ===\n");

    /* Static scheduler allocation */
    static Scheduler tick_sched;

    /* Initialize scheduler */
    CrmError err = scheduler_init(&tick_sched);
    if (err != CRM_OK) {
        fprintf(stderr, "Failed to initialize scheduler: %d\n", err);
        return 1;
    }

    /* Schedule several jobs */
    scheduler_run_after(&tick_sched, 100, example_job, "Job 1", NULL);
    scheduler_run_after(&tick_sched, 200, example_job, "Job 2", NULL);
    scheduler_run_after(&tick_sched, 300, example_job, "Job 3", NULL);

    printf("Manually ticking scheduler...\n");

    /* Manually tick the scheduler in a loop */
    for (int i = 0; i < 10; i++) {
        int executed = scheduler_tick(&tick_sched);
        if (executed > 0) {
            printf("Tick %d: Executed %d job(s)\n", i, executed);
        }
        usleep(50000);  /* 50ms */
    }

    /* Cleanup */
    scheduler_cleanup(&tick_sched);
    printf("Scheduler cleaned up\n");

    return 0;
}

int main(void) {
    printf("Scheduler Examples - NASA Rule 3 Compliant\n");
    printf("==========================================\n");

    /* Run examples */
    if (example_global_scheduler() != 0) {
        return 1;
    }

    if (example_custom_static_scheduler() != 0) {
        return 1;
    }

    if (example_manual_tick() != 0) {
        return 1;
    }

    printf("\n=== All Examples Completed Successfully ===\n");
    printf("\nKey Points:\n");
    printf("  - No malloc() used for scheduler allocation\n");
    printf("  - No free() used for scheduler cleanup\n");
    printf("  - Static allocation via global or local static\n");
    printf("  - NASA Rule 3 compliant\n");

    return 0;
}
