/* [Event] messages pushed to clients (owner: M1) */
#ifndef SCHED_EVENTS_H
#define SCHED_EVENTS_H
#include <stdint.h>
#include "jobs.h"

/* Sends MSG_S_EVENT to every client logged in as the job's user. */
void events_to_owner(const job_t *j, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Same, for a user and job id given directly (job_id 0 if not about one job). */
void events_to_user(const char *user, uint32_t job_id, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/* Tells everyone following the job's logs that it has finished. */
void events_log_end(const job_t *j);
#endif
