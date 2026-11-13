/* Job record (owner: M1). Full lifecycle fields defined now, used in later weeks. */
#ifndef SCHED_JOBS_H
#define SCHED_JOBS_H
#include <stdint.h>
#include <time.h>
#include "protocol.h"

#define MAX_DEPS 32

typedef struct {
    uint32_t id;
    char     user[MAX_USERNAME];
    char     path[MAX_PATH_LEN];
    char     hash[HASH_LEN];          /* filled in when caching is added */
    uint32_t cores, ram_mb, gpu, time_s, prio;     /* prio 1..3 */
    int      preemptible;
    uint32_t group_id;
    uint32_t deps[MAX_DEPS];
    int      ndeps;
    job_state_t state;
    int      attempts;                /* retries used (preempt/migrate do not count) */
    int      worker_id;               /* 0 = not assigned */
    int      excluded_worker;         /* set by migrate */
    time_t   submitted_at, queued_at; /* queued_at drives aging */
    uint64_t seq;                     /* submission order */
} job_t;

const char *job_state_name(job_state_t s);
#endif
