/* [Event] messages pushed to a job's owner (owner: M1) */
#ifndef SCHED_EVENTS_H
#define SCHED_EVENTS_H
#include "jobs.h"

/* Sends MSG_S_EVENT to every client logged in as the job's user. */
void events_to_owner(const job_t *j, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
#endif
