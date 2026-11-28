/* Job record and job table (owner: M1).
 * The "queue" is the set of jobs in state QUEUED. Submits are refused once it
 * holds QUEUE_CAP jobs, but jobs the scheduler requeues itself are never dropped. */
#include <stdio.h>
#include <string.h>
#include "jobs.h"
#include "log.h"

static job_t table[MAX_JOBS];
static int   njobs;
static int   nqueued;

const char *job_state_name(job_state_t s)
{
    static const char *names[] = {
        "WAITING", "QUEUED", "RUNNING", "COMPLETED",
        "FAILED", "CANCELLED", "LOST", "FAILED_PERMANENT",
    };
    return names[s];
}

job_t *jobs_create(const char *user, const char *path, uint32_t cores,
                   uint32_t ram_mb, uint32_t gpu, uint32_t time_s, uint32_t prio)
{
    if (njobs >= MAX_JOBS) return NULL;
    job_t *j = &table[njobs];
    memset(j, 0, sizeof *j);
    j->id  = (uint32_t)(njobs + 1);
    j->seq = j->id;
    njobs++;
    snprintf(j->user, sizeof j->user, "%s", user);
    snprintf(j->path, sizeof j->path, "%s", path);
    j->cores = cores; j->ram_mb = ram_mb; j->gpu = gpu;
    j->time_s = time_s; j->prio = prio;
    j->state = JOB_QUEUED;
    j->submitted_at = j->queued_at = time(NULL);
    nqueued++;
    return j;
}

job_t *jobs_find(uint32_t id)
{
    if (id < 1 || id > (uint32_t)njobs) return NULL;
    return &table[id - 1];
}

job_t *jobs_slot(int i)
{
    return (i >= 0 && i < njobs) ? &table[i] : NULL;
}

int jobs_queued_count(void) { return nqueued; }

void job_set_state(job_t *j, job_state_t s, const char *why)
{
    if (j->state == s) return;
    if (j->state == JOB_QUEUED) nqueued--;
    log_line("SCHEDULER", "Job %u %s -> %s%s%s", j->id, job_state_name(j->state),
             job_state_name(s), why ? " " : "", why ? why : "");
    j->state = s;
    if (s == JOB_QUEUED) { nqueued++; j->queued_at = time(NULL); }
}
