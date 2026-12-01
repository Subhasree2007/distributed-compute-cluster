/* Job dependencies and groups (Section 8). Owner: M3 */
#include "deps.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "events.h"
#include "jobs.h"
#include "log.h"
#include "protocol.h"

static int is_bad_end(job_state_t s)
{
    return s == JOB_FAILED || s == JOB_FAILED_PERMANENT || s == JOB_CANCELLED;
}

static int add_unique(uint32_t *out, int *n, uint32_t id)
{
    for (int i = 0; i < *n; i++)
        if (out[i] == id)
            return 0;
    if (*n == MAX_DEPS)
        return -1;
    out[(*n)++] = id;
    return 0;
}

int deps_resolve(const char *user, const uint32_t *wire, uint32_t n, uint32_t *out, int *nout)
{
    *nout = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t v = ntohl(wire[i]);
        if (v & DEP_GROUP_FLAG) {
            uint32_t g = v & ~DEP_GROUP_FLAG;
            int found = 0;
            for (int k = 0; g != 0; k++) {
                job_t *d = jobs_slot(k);
                if (!d)
                    break;
                if (d->group_id != g)
                    continue;
                found = 1;
                if (add_unique(out, nout, d->id) < 0) {
                    log_line("SCHEDULER", "Rejected submit from %s: more than %d dependencies after expanding groups",
                             user, MAX_DEPS);
                    return SUBMIT_INVALID;
                }
            }
            if (!found) {
                log_line("SCHEDULER", "Rejected submit from %s: dependency on unknown group %u", user, g);
                return SUBMIT_BAD_DEP;
            }
        } else {
            if (v == 0 || jobs_find(v) == NULL) {
                log_line("SCHEDULER", "Rejected submit from %s: dependency on unknown job %u", user, v);
                return SUBMIT_BAD_DEP;
            }
            if (add_unique(out, nout, v) < 0) {
                log_line("SCHEDULER", "Rejected submit from %s: more than %d dependencies", user, MAX_DEPS);
                return SUBMIT_INVALID;
            }
        }
    }
    return 0;
}

/* 1 = all dependencies COMPLETED, 0 = still waiting, -1 = one ended badly (*bad = its id). */
static int check(const job_t *j, uint32_t *bad)
{
    int all_done = 1;
    for (int i = 0; i < j->ndeps; i++) {
        const job_t *d = jobs_find(j->deps[i]);
        if (d == NULL || is_bad_end(d->state)) {     
            *bad = j->deps[i];
            return -1;
        }
        if (d->state != JOB_COMPLETED)
            all_done = 0;
    }
    return all_done ? 1 : 0;
}

static void cancel_waiting(job_t *j, uint32_t bad)
{
    const job_t *d = jobs_find(bad);
    const char *what = d ? job_state_name(d->state) : "missing";
    char why[96];
    snprintf(why, sizeof why, "(dependency Job %u %s)", bad, what);
    job_set_state(j, JOB_CANCELLED, why);
    events_to_owner(j, "Job %u WAITING -> CANCELLED (dependency Job %u %s).", j->id, bad, what);
    events_log_end(j);
}

static void release(job_t *j)
{
    job_set_state(j, JOB_QUEUED, "(dependency satisfied)");
    j->queued_at = time(NULL);                        
    events_to_owner(j, "Job %u moved from WAITING to QUEUED (dependency satisfied).", j->id);
}

void deps_attach(job_t *j, const uint32_t *ids, int n)
{
    if (n <= 0)
        return;
    memcpy(j->deps, ids, (size_t)n * sizeof ids[0]);
    j->ndeps = n;

    uint32_t bad = 0;
    int r = check(j, &bad);
    if (r < 0) {
        const job_t *d = jobs_find(bad);
        const char *what = d ? job_state_name(d->state) : "missing";
        char why[96];
        snprintf(why, sizeof why, "(dependency Job %u already %s)", bad, what);
        job_set_state(j, JOB_CANCELLED, why);
        events_to_owner(j, "Job %u CANCELLED at submit (dependency Job %u already %s).", j->id, bad, what);
        events_log_end(j);
    } else if (r == 0) {
        job_set_state(j, JOB_WAITING, "(waiting on dependencies)");
    }
}

void deps_update(void)
{
    int changed;
    do {                                              
        changed = 0;
        for (int i = 0; ; i++) {
            job_t *j = jobs_slot(i);
            if (!j)
                break;
            if (j->state != JOB_WAITING)
                continue;
            uint32_t bad = 0;
            int r = check(j, &bad);
            if (r < 0) {
                cancel_waiting(j, bad);
                changed = 1;
            } else if (r > 0) {
                release(j);
                changed = 1;
            }
        }
    } while (changed);
}
