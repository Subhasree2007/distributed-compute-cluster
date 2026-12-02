/* Scheduling pass and heartbeat supervision (owner: M1).
 * Pass: order the QUEUED jobs, then for each one match workers, choose one, start it. */
#include <arpa/inet.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "checkpoint.h"
#include "conn.h"
#include "cron.h"
#include "deps.h"
#include "transfer.h"
#include "events.h"
#include "jobs.h"
#include "log.h"
#include "net.h"
#include "sched.h"
#include "workers.h"

#define AGING_SECONDS    10
#define SUSPECT_AFTER_MS 2500     /* one missed heartbeat (2 s) plus a little slack */
#define DEAD_AFTER_MS    6500     /* three missed heartbeats (6 s) plus a little slack */
#define MAX_USERS        256      /* distinct users tracked for fair-share quotas */

sched_algo_t g_algo = ALGO_FIFO;

static job_t *order[MAX_JOBS];
static time_t pass_now;
static int    dirty;
static long   last_pass_ms, last_check_ms;

void sched_kick(void) { dirty = 1; }

/* ---------- fair-share quotas (11) ---------- */

/* Cores held by each user's RUNNING jobs, rebuilt at the start of every pass
 * and updated as the pass starts jobs. */
typedef struct {
    char     user[MAX_USERNAME];
    uint32_t cores;
} usage_t;

static usage_t  usage[MAX_USERS];
static int      nusage;
static uint32_t cluster_cores;      /* total cores of every worker that is not DEAD */

static usage_t *usage_of(const char *user)
{
    for (int i = 0; i < nusage; i++)
        if (strcmp(usage[i].user, user) == 0) return &usage[i];
    if (nusage == MAX_USERS) return NULL;
    usage_t *u = &usage[nusage++];
    snprintf(u->user, sizeof u->user, "%s", user);
    u->cores = 0;
    return u;
}

static void usage_rebuild(void)
{
    nusage = 0;
    cluster_cores = 0;
    for (int i = 0; i < MAX_WORKERS; i++) {
        worker_t *w = workers_slot(i);
        if (w && w->state != W_DEAD) cluster_cores += w->total_cores;
    }
    for (int i = 0; ; i++) {
        job_t *j = jobs_slot(i);
        if (!j) break;
        if (j->state != JOB_RUNNING) continue;
        usage_t *u = usage_of(j->user);
        if (u) u->cores += j->cores;
    }
}

/* More than 50% of the cluster's cores. Exactly 50% is not over quota. */
static int over_quota(const char *user)
{
    usage_t *u = usage_of(user);
    return u && cluster_cores > 0 && 2ull * u->cores > cluster_cores;
}

/* If j's user is over quota and a different user, who is not, still has a QUEUED
 * job in this pass, returns that job: j must be skipped in its favour. */
static job_t *quota_rival(const job_t *j, job_t **list, int n)
{
    if (!over_quota(j->user)) return NULL;
    for (int i = 0; i < n; i++) {
        job_t *k = list[i];
        if (k->state != JOB_QUEUED || strcmp(k->user, j->user) == 0) continue;
        if (!over_quota(k->user)) return k;
    }
    return NULL;
}

/* ---------- preemption (10) ---------- */

/* A preempted job waits until the priority 1 job that took its resources has
 * started. If that job is cancelled or fails first, the hold is released. */
static int held_for_preemptor(job_t *j)
{
    if (!j->preempt_for) return 0;
    job_t *p = jobs_find(j->preempt_for);
    if (p && p->state == JOB_QUEUED) return 1;
    j->preempt_for = 0;
    return 0;
}

/* Victim order: lowest priority (highest number) first, then most recently submitted. */
static int cmp_victims(const void *a, const void *b)
{
    const job_t *x = *(job_t *const *)a, *y = *(job_t *const *)b;
    if (x->prio != y->prio) return x->prio > y->prio ? -1 : 1;
    if (x->seq != y->seq)   return x->seq > y->seq ? -1 : 1;
    return 0;
}

/* Fills victims[] with just enough preemptible jobs on w to fit j, in victim order.
 * Returns how many, or -1 if killing every preemptible job there is still not enough. */
static int pick_victims(const worker_t *w, const job_t *j, job_t **victims)
{
    if (w->state != W_ALIVE || w->total_cores < j->cores ||
        w->total_ram < j->ram_mb || w->total_gpu < j->gpu)
        return -1;
    static job_t *cand[MAX_JOBS];
    int nc = 0;
    for (int i = 0; ; i++) {
        job_t *k = jobs_slot(i);
        if (!k) break;
        if (k->state == JOB_RUNNING && k->worker_id == w->id && k->preemptible &&
            !k->preempting && !k->cancel_by[0] && k->excluded_worker != w->id)
            cand[nc++] = k;
    }
    qsort(cand, (size_t)nc, sizeof cand[0], cmp_victims);

    uint32_t cores = w->free_cores, ram = w->free_ram, gpu = w->free_gpu;
    int nv = 0;
    for (int i = 0; i < nc; i++) {
        if (cores >= j->cores && ram >= j->ram_mb && gpu >= j->gpu) break;
        victims[nv++] = cand[i];
        cores += cand[i]->cores;
        ram   += cand[i]->ram_mb;
        gpu   += cand[i]->gpu;
    }
    if (cores < j->cores || ram < j->ram_mb || gpu < j->gpu) return -1;
    return nv;
}

/* Step 4 for a priority 1 job: kill just enough preemptible jobs on one worker.
 * Returns 1 if a preemption is under way for j, 0 if none is possible. */
static int try_preempt(job_t *j)
{
    if (j->prio != 1) return 0;

    for (int i = 0; ; i++) {                       /* already waiting for kills to finish? */
        job_t *k = jobs_slot(i);
        if (!k) break;
        if (k->preempting && k->preempt_for == j->id && k->state == JOB_RUNNING) return 1;
    }

    static job_t *vict[MAX_JOBS], *best[MAX_JOBS];
    worker_t *target = NULL;
    int nbest = 0;
    for (int i = 0; i < MAX_WORKERS; i++) {        /* the worker needing the fewest kills */
        worker_t *w = workers_slot(i);
        if (!w || w->fd < 0) continue;
        int nv = pick_victims(w, j, vict);
        if (nv <= 0 || (target && nv >= nbest)) continue;
        target = w;
        nbest = nv;
        memcpy(best, vict, (size_t)nv * sizeof vict[0]);
    }
    if (!target) return 0;

    for (int i = 0; i < nbest; i++) {
        job_t *k = best[i];
        msg_cancel_job_t m = { htonl(k->id) };
        if (send_msg(target->fd, MSG_S_PREEMPT_JOB, &m, sizeof m) < 0) {
            log_line("SCHEDULER", "Could not send preemption of Job %u to Worker %d", k->id, target->id);
            return 0;
        }
        k->preempting = 1;
        k->preempt_for = j->id;
        log_line("SCHEDULER", "Job %u (prio %u) preempted on Worker %d to make room for Job %u (prio 1)",
                 k->id, k->prio, target->id, j->id);
        events_to_owner(k, "Job %u is being preempted on Worker %d for priority 1 Job %u.",
                        k->id, target->id, j->id);
    }
    return 1;
}

/* ---------- scheduling pass ---------- */

/* PRIORITY: every 10 s in the queue improves priority by 1, never below 1. */
static void age_jobs(void)
{
    if (g_algo != ALGO_PRIORITY) return;
    for (int i = 0; ; i++) {
        job_t *j = jobs_slot(i);
        if (!j) break;
        if (j->state != JOB_QUEUED) continue;

        long elapsed = (long)(pass_now - j->queued_at);
        if (elapsed < AGING_SECONDS) continue;

        uint32_t steps = (uint32_t)(elapsed / AGING_SECONDS);
        j->queued_at += (time_t)(steps * AGING_SECONDS);

        if (j->prio > 1) {
            uint32_t old_prio = j->prio;
            j->prio = (j->prio > steps) ? (j->prio - steps) : 1;
            log_line("SCHEDULER", "Job %u aged: priority %u -> %u",
                     j->id, old_prio, j->prio);
        }
    }
}

static int cmp_jobs(const void *a, const void *b)
{
    const job_t *x = *(job_t *const *)a, *y = *(job_t *const *)b;
    if (g_algo == ALGO_PRIORITY) {
        if (x->prio != y->prio) return x->prio < y->prio ? -1 : 1;
    }
    if (x->seq != y->seq) return x->seq < y->seq ? -1 : 1;
    return 0;
}

/* Step 2: ALIVE, with enough free cores, RAM and GPUs. */
static int qualifies(const worker_t *w, const job_t *j)
{
    return w->state == W_ALIVE && w->free_cores >= j->cores &&
           w->free_ram >= j->ram_mb && w->free_gpu >= j->gpu;
}

static int prefer(const worker_t *a, const worker_t *b, const job_t *j)
{
    int a_idle = a->running_jobs == 0, b_idle = b->running_jobs == 0;
    if (a_idle != b_idle) return a_idle;
    int a_has = worker_has_hash(a, j->hash), b_has = worker_has_hash(b, j->hash);
    if (a_has != b_has) return a_has;
    if (a->cpu_load != b->cpu_load) return a->cpu_load < b->cpu_load;
    if (a->running_jobs != b->running_jobs) return a->running_jobs < b->running_jobs;
    return a->id < b->id;
}

static worker_t *choose_worker(const job_t *j, worker_t **runner_up)
{
    worker_t *best = NULL, *second = NULL;
    /* A just-migrated job skips the worker it left, unless no other worker qualifies (14). */
    for (int skip = j->excluded_worker; ; skip = 0) {
        for (int i = 0; i < MAX_WORKERS; i++) {
            worker_t *w = workers_slot(i);
            if (!w || !qualifies(w, j) || w->id == skip) continue;
            if (!best || prefer(w, best, j))            { second = best; best = w; }
            else if (!second || prefer(w, second, j))   { second = w; }
        }
        if (best || !skip) break;
    }
    *runner_up = second;
    return best;
}

static void why_chosen(const worker_t *win, const worker_t *lose, const job_t *j, char *buf, size_t n)
{
    int w_idle = win->running_jobs == 0, l_idle = lose->running_jobs == 0;
    int w_has = worker_has_hash(win, j->hash), l_has = worker_has_hash(lose, j->hash);
    if (w_idle != l_idle)
        snprintf(buf, n, "idle vs busy");
    else if (w_has != l_has)
        snprintf(buf, n, "binary cached vs not cached, both %s", w_idle ? "idle" : "busy");
    else if (win->cpu_load != lose->cpu_load)
        snprintf(buf, n, "CPU %u%% vs %u%%", win->cpu_load, lose->cpu_load);
    else if (win->running_jobs != lose->running_jobs)
        snprintf(buf, n, "CPU tied at %u%%, %d running jobs vs %d",
                 win->cpu_load, win->running_jobs, lose->running_jobs);
    else
        snprintf(buf, n, "all tied, lowest worker id");
}


static void run_pass(void)
{
    int n = 0;
    for (int i = 0; ; i++) {
        job_t *j = jobs_slot(i);
        if (!j) break;
        if (j->state == JOB_QUEUED) order[n++] = j;
    }
    if (n == 0) return;

    pass_now = time(NULL);
    age_jobs();
    qsort(order, (size_t)n, sizeof order[0], cmp_jobs);          /* step 1: order */
    usage_rebuild();

    for (int i = 0; i < n; i++) {
        job_t *j = order[i];

        if (held_for_preemptor(j)) continue;                      /* preempted-job hold (10) */

        job_t *rival = quota_rival(j, order, n);                  /* quota check (11) */
        if (rival) {
            if (j->quota_logged_for != rival->id) {               /* once per pair, not every tick */
                log_line("SCHEDULER", "Skipping Job %u (user %s, quota exceeded) in favor of Job %u (user %s)",
                         j->id, j->user, rival->id, rival->user);
                j->quota_logged_for = rival->id;
            }
            continue;
        }

        worker_t *second;
        worker_t *w = choose_worker(j, &second);                  /* steps 2 and 3 */
        if (!w) {                                                 /* step 4: no match */
            try_preempt(j);
            if (g_algo == ALGO_FIFO) break;
            continue;
        }

        if (second) {                                             /* log the decision first */
            char why[96];
            why_chosen(w, second, j, why, sizeof why);
            log_line("SCHEDULER", "Job %u -> Worker %d (chosen over %d: %s)",
                     j->id, w->id, second->id, why);
        } else {
            log_line("SCHEDULER", "Job %u -> Worker %d (only qualifying worker)", j->id, w->id);
        }
        if (transfer_send_job(w, j) < 0) {                        /* ASSIGN, then binary or "cached" */
            log_line("SCHEDULER", "Could not send Job %u to Worker %d, it stays QUEUED", j->id, w->id);
            continue;
        }

        workers_reserve(w, j);
        usage_t *u = usage_of(j->user);
        if (u) u->cores += j->cores;
        j->worker_id = w->id;
        j->excluded_worker = 0;                  /* a migration only steers this one start */
        j->diagnosis[0] = '\0';                  /* "Migrated"/"Preempted" was about the last run */
        j->attempts++;
        job_set_state(j, JOB_RUNNING, NULL);
        if (j->attempts > 1)
            events_to_owner(j, "Job %u (attempt %d) RUNNING on Worker %d.", j->id, j->attempts, w->id);
        else
            events_to_owner(j, "Job %u RUNNING on Worker %d.", j->id, w->id);
    }
}

/* ---------- heartbeat supervision (4C) ---------- */

/* Sends a warning once to each user that has a job RUNNING on the worker. */
static void warn_owners(const worker_t *w, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
static void warn_owners(const worker_t *w, const char *fmt, ...)
{
    char text[MAX_EVENT_LEN];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);

    char seen[16][MAX_USERNAME];
    int nseen = 0;
    for (int i = 0; ; i++) {
        job_t *j = jobs_slot(i);
        if (!j) break;
        if (j->state != JOB_RUNNING || j->worker_id != w->id) continue;
        int dup = 0;
        for (int k = 0; k < nseen; k++) if (strcmp(seen[k], j->user) == 0) dup = 1;
        if (dup || nseen == 16) continue;
        snprintf(seen[nseen++], MAX_USERNAME, "%s", j->user);
        events_to_user(j->user, 0, "%s", text);
    }
}

void sched_worker_suspected(worker_t *w, const char *why)
{
    if (w->state != W_ALIVE) return;
    workers_set_state(w, W_SUSPECTED, why);
    warn_owners(w, "WARNING: Worker %d SUSPECTED %s.", w->id, why);
}

/* RUNNING -> LOST -> QUEUED, or FAILED_PERMANENT once the attempts are used up. */
static void rescue_jobs(const worker_t *w)
{
    for (int i = 0; ; i++) {
        job_t *j = jobs_slot(i);
        if (!j) break;
        if (j->state != JOB_RUNNING || j->worker_id != w->id) continue;
        j->worker_id = 0;
        j->preempting = 0;                         /* the worker died first: a normal rescue */
        j->preempt_for = 0;

        if (j->cancel_by[0]) {                    /* the user wanted it dead anyway */
            job_set_state(j, JOB_CANCELLED, "(worker lost after cancel request)");
            events_to_owner(j, "Job %u CANCELLED (requested by %s).", j->id, j->cancel_by);
            events_log_end(j);
        } else if (j->attempts >= MAX_ATTEMPTS) {
            log_line("SCHEDULER", "Job %u RUNNING -> LOST -> FAILED_PERMANENT", j->id);
            job_set_state_quiet(j, JOB_FAILED_PERMANENT);
            events_to_owner(j, "Job %u FAILED_PERMANENT after %d attempts (worker lost).",
                            j->id, j->attempts);
            events_log_end(j);
        } else {
            log_line("SCHEDULER", "Job %u RUNNING -> LOST -> QUEUED", j->id);
            j->queued_at = time(NULL);
            job_set_state_quiet(j, JOB_QUEUED);
            events_to_owner(j, "Job %u (attempt %d) moved back to QUEUED.", j->id, j->attempts);
        }
    }
    sched_kick();
}

static void worker_dead(worker_t *w)
{
    workers_set_state(w, W_DEAD, "(3 missed heartbeats)");
    warn_owners(w, "WARNING: Worker %d DEAD.", w->id);
    rescue_jobs(w);
    if (w->fd >= 0) {                              /* frozen but still connected */
        int fd = w->fd;
        w->fd = -1;
        conn_close_fd(fd);
    }
}

static void check_heartbeats(void)
{
    long now = mono_ms();
    for (int i = 0; i < MAX_WORKERS; i++) {
        worker_t *w = workers_slot(i);
        if (!w || w->state == W_DEAD) continue;
        long silent = now - w->last_hb_ms;
        w->missed_hb = (int)(silent / (HEARTBEAT_SEC * 1000));
        if (silent >= DEAD_AFTER_MS)
            worker_dead(w);
        else if (silent >= SUSPECT_AFTER_MS)
            sched_worker_suspected(w, "(missed heartbeat)");
    }
}

void sched_tick(void)
{
    long now = mono_ms();
    cron_tick();      /* Section 12: inject due copies */
    deps_update();    /* Section 8: WAITING -> QUEUED / CANCELLED */
    if (now - last_check_ms >= 100) {              /* cheap, but not on every message */
        last_check_ms = now;
        check_heartbeats();
    }
    if (dirty || now - last_pass_ms >= 1000) {     /* at least once per second */
        dirty = 0;
        last_pass_ms = now;
        run_pass();
    }
}
