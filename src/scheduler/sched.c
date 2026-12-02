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
#include "events.h"
#include "jobs.h"
#include "log.h"
#include "net.h"
#include "sched.h"
#include "workers.h"

#define AGING_SECONDS    10
#define SUSPECT_AFTER_MS 2500     /* one missed heartbeat (2 s) plus a little slack */
#define DEAD_AFTER_MS    6500     /* three missed heartbeats (6 s) plus a little slack */

sched_algo_t g_algo = ALGO_FIFO;

static job_t *order[MAX_JOBS];
static time_t pass_now;
static int    dirty;
static long   last_pass_ms, last_check_ms;

void sched_kick(void) { dirty = 1; }

/* ---------- scheduling pass ---------- */

/* PRIORITY: every 10 s in the queue improves priority by 1, never below 1. */
static int effective_prio(const job_t *j)
{
    int p = (int)j->prio;
    if (g_algo == ALGO_PRIORITY) p -= (int)((pass_now - j->queued_at) / AGING_SECONDS);
    return p < 1 ? 1 : p;
}

static int cmp_jobs(const void *a, const void *b)
{
    const job_t *x = *(job_t *const *)a, *y = *(job_t *const *)b;
    if (g_algo == ALGO_PRIORITY) {
        int px = effective_prio(x), py = effective_prio(y);
        if (px != py) return px < py ? -1 : 1;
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

/* Step 3 tiebreak (4D): lower CPU load, then fewer running jobs.
 * Section 13 will put "idle" and "binary cached" in front of these. */
static int prefer(const worker_t *a, const worker_t *b)
{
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
            if (!best || prefer(w, best))            { second = best; best = w; }
            else if (!second || prefer(w, second))   { second = w; }
        }
        if (best || !skip) break;
    }
    *runner_up = second;
    return best;
}

static void why_chosen(const worker_t *win, const worker_t *lose, char *buf, size_t n)
{
    if (win->cpu_load != lose->cpu_load)
        snprintf(buf, n, "CPU %u%% vs %u%%", win->cpu_load, lose->cpu_load);
    else if (win->running_jobs != lose->running_jobs)
        snprintf(buf, n, "CPU tied at %u%%, %d running jobs vs %d",
                 win->cpu_load, win->running_jobs, lose->running_jobs);
    else
        snprintf(buf, n, "all tied, lowest worker id");
}

/* transfer_mode 0 = the worker runs `path` by name. Binary transfer and caching
 * (modes 1 and 2) come with Section 13. */
static int send_assign(const worker_t *w, const job_t *j)
{
    msg_assign_job_t m;
    memset(&m, 0, sizeof m);
    m.job_id = htonl(j->id);
    m.cores  = htonl(j->cores);
    m.ram_mb = htonl(j->ram_mb);
    m.time_s = htonl(j->time_s);
    m.gpu    = htonl(j->gpu);
    m.transfer_mode  = htonl(0);
    m.file_size      = htonl(0);
    m.has_checkpoint = htonl(j->ckpt ? 1 : 0);
    snprintf(m.path, sizeof m.path, "%s", j->path);
    if (send_msg(w->fd, MSG_S_ASSIGN_JOB, &m, sizeof m) < 0) return -1;
    return ckpt_send(w->fd, w->id, j);           /* the checkpoint follows the ASSIGN (14) */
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
    qsort(order, (size_t)n, sizeof order[0], cmp_jobs);          /* step 1: order */

    for (int i = 0; i < n; i++) {
        job_t *j = order[i];
        worker_t *second;
        worker_t *w = choose_worker(j, &second);                  /* steps 2 and 3 */

        if (w && send_assign(w, j) < 0) {
            log_line("SCHEDULER", "Could not send Job %u to Worker %d", j->id, w->id);
            w = NULL;
        }
        if (!w) {                                                 /* step 4: no match */
            if (g_algo == ALGO_FIFO) break;
            continue;
        }

        if (second) {
            char why[96];
            why_chosen(w, second, why, sizeof why);
            log_line("SCHEDULER", "Job %u -> Worker %d (chosen over %d: %s)",
                     j->id, w->id, second->id, why);
        } else {
            log_line("SCHEDULER", "Job %u -> Worker %d (only qualifying worker)", j->id, w->id);
        }

        workers_reserve(w, j);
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
