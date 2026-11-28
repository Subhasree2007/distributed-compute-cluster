/* Job record and job table (owner: M1) */
#ifndef SCHED_JOBS_H
#define SCHED_JOBS_H
#include <stdint.h>
#include <time.h>
#include "protocol.h"

#define MAX_JOBS 16384          /* jobs are never freed; ids are table index + 1 */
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
    int      attempts;                /* starts used (preempt/migrate do not count) */
    int      worker_id;               /* 0 = not assigned */
    int      excluded_worker;         /* set by migrate */
    time_t   submitted_at, queued_at; /* queued_at drives aging */
    uint64_t seq;                     /* submission order */
    int32_t  exit_code;
    uint32_t peak_ram_mb, cpu_time_ms;
    char     diagnosis[MAX_DIAG_LEN];
} job_t;

/* Creates a QUEUED job. Returns NULL if the job table is full. */
job_t      *jobs_create(const char *user, const char *path, uint32_t cores,
                        uint32_t ram_mb, uint32_t gpu, uint32_t time_s, uint32_t prio);
job_t      *jobs_find(uint32_t id);
job_t      *jobs_slot(int i);            /* NULL once i >= number of jobs */
int         jobs_queued_count(void);     /* jobs currently in state QUEUED */

/* Changes state, keeps the queued counter right and logs the transition. */
void        job_set_state(job_t *j, job_state_t s, const char *why);
const char *job_state_name(job_state_t s);
#endif
