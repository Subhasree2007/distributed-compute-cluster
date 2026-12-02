/* Job record and job table (owner: M1) */
#ifndef SCHED_JOBS_H
#define SCHED_JOBS_H
#include <stdint.h>
#include <time.h>
#include "protocol.h"

#define MAX_JOBS        16384    /* jobs are never freed; ids are table index + 1 */
#define MAX_DEPS        32
#define JOB_OUTPUT_CAP  65536    /* output kept in memory per job (6) */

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
    uint32_t cur_ram_mb, page_faults;       /* live telemetry (5D) */
    char     cancel_by[MAX_USERNAME];       /* who asked for the cancel, "" if nobody */
    char    *out;                           /* last JOB_OUTPUT_CAP bytes of output, a ring */
    uint64_t out_total;                     /* bytes of output ever received */
    char    *ckpt;                          /* newest checkpoint (14), NULL if none */
    uint32_t ckpt_len, ckpt_seq;
    time_t   ckpt_at;                       /* when it arrived, for its age in status */
    uint32_t quota_logged_for;              /* job last logged as favoured over this one (11) */
    int      preempting;                    /* PREEMPT sent, waiting for the worker's report (10) */
    uint32_t preempt_for;                   /* priority 1 job this one made room for; 0 = none */
} job_t;

/* Creates a QUEUED job. Returns NULL if the job table is full. */
job_t      *jobs_create(const char *user, const char *path, uint32_t cores,
                        uint32_t ram_mb, uint32_t gpu, uint32_t time_s, uint32_t prio);
job_t      *jobs_find(uint32_t id);
job_t      *jobs_slot(int i);            /* NULL once i >= number of jobs */
int         jobs_queued_count(void);     /* jobs currently in state QUEUED */

/* Changes state, keeps the queued counter right and logs the transition. */
void        job_set_state(job_t *j, job_state_t s, const char *why);
/* Same without the log line, for transitions the caller logs itself. */
void        job_set_state_quiet(job_t *j, job_state_t s);
int         job_is_done(job_state_t s);  /* COMPLETED, FAILED, CANCELLED, FAILED_PERMANENT */
const char *job_state_name(job_state_t s);

/* Per-job output buffer. */
void        jobs_output_append(job_t *j, const char *data, uint32_t len);
/* Copies up to cap bytes of the most recent output, oldest first. Returns the count. */
uint32_t    jobs_output_copy(const job_t *j, char *dst, uint32_t cap);
#endif
