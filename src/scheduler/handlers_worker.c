/* Handlers for messages sent by workers (owner: M1) */
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "checkpoint.h"
#include "conn.h"
#include "events.h"
#include "handlers.h"
#include "jobs.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "sched.h"
#include "transfer.h"
#include "workers.h"

static worker_t *worker_of(const conn_t *c)
{
    return c->kind == CONN_WORKER ? workers_by_id(c->worker_id) : NULL;
}

static int on_register(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_register_t) || c->kind != CONN_UNKNOWN) return -1;
    msg_register_t r;
    memcpy(&r, buf, sizeof r);
    uint32_t cores = ntohl(r.cores), ram = ntohl(r.ram_mb), gpu = ntohl(r.gpu);

    worker_t *w = workers_add(c->fd, cores, ram, gpu);
    if (!w) {
        log_line("SCHEDULER", "Worker table full, rejecting connection");
        return -1;
    }
    c->kind = CONN_WORKER;
    c->worker_id = w->id;
    transfer_worker_reset(w);                    /* a reused slot must not inherit old cache hashes */

    msg_register_ack_t ack = { htonl((uint32_t)w->id) };
    if (send_msg(c->fd, MSG_S_REGISTER_ACK, &ack, sizeof ack) < 0) return -1;
    log_line("SCHEDULER", "Worker %d connected. Cores: %u, RAM: %uMB, GPU: %u",
             w->id, cores, ram, gpu);
    sched_kick();
    return 0;
}

/* msg_heartbeat_t, then running_jobs x job_telemetry_t */
static int on_heartbeat(conn_t *c, const void *buf, uint32_t len)
{
    worker_t *w = worker_of(c);
    if (!w || w->state == W_DEAD || len < sizeof(msg_heartbeat_t)) return -1;
    msg_heartbeat_t hb;
    memcpy(&hb, buf, sizeof hb);
    uint32_t n = ntohl(hb.running_jobs);

    w->cpu_load = ntohl(hb.cpu_load_pct);
    if (w->cpu_load > 100) w->cpu_load = 100;
    w->last_hb = time(NULL);
    w->last_hb_ms = mono_ms();
    w->missed_hb = 0;
    if (w->state == W_SUSPECTED) workers_set_state(w, W_ALIVE, "(heartbeat arrived)");

    if (n > MAX_TELEM_JOBS || len != sizeof hb + n * sizeof(job_telemetry_t)) {
        log_line("SCHEDULER", "Worker %d heartbeat has bad length %u for %u jobs, ignoring telemetry",
                 w->id, len, n);
        return 0;                                /* the heartbeat itself still counts */
    }
    const uint8_t *p = (const uint8_t *)buf + sizeof hb;
    for (uint32_t k = 0; k < n; k++) {
        job_telemetry_t t;
        memcpy(&t, p + k * sizeof t, sizeof t);
        job_t *j = jobs_find(ntohl(t.job_id));
        if (!j || j->state != JOB_RUNNING || j->worker_id != w->id) continue;
        j->cur_ram_mb  = ntohl(t.cur_ram_mb);
        j->page_faults = ntohl(t.page_faults);
        j->cpu_time_ms = ntohl(t.cpu_time_ms);
        if (j->cur_ram_mb > j->peak_ram_mb) j->peak_ram_mb = j->cur_ram_mb;
    }
    sched_kick();
    return 0;
}

/* msg_progress_t, then len bytes of output text */
static int on_progress(conn_t *c, const void *buf, uint32_t len)
{
    worker_t *w = worker_of(c);
    if (!w || len < sizeof(msg_progress_t)) return -1;
    msg_progress_t p;
    memcpy(&p, buf, sizeof p);
    uint32_t id = ntohl(p.job_id), n = ntohl(p.len);
    if (len != sizeof p + n) return -1;

    job_t *j = jobs_find(id);
    if (!j || j->worker_id != w->id || j->state != JOB_RUNNING) return 0;   /* stale */
    const char *data = (const char *)buf + sizeof p;
    jobs_output_append(j, data, n);
    conn_forward_log(id, data, n, 0);
    return 0;
}

/* msg_checkpoint_t, then len bytes: a running job's newest checkpoint (14) */
static int on_checkpoint(conn_t *c, const void *buf, uint32_t len)
{
    worker_t *w = worker_of(c);
    if (!w || len < sizeof(msg_checkpoint_t)) return -1;
    msg_checkpoint_t h;
    memcpy(&h, buf, sizeof h);
    uint32_t id = ntohl(h.job_id), n = ntohl(h.len);
    if (n > MAX_CKPT_LEN || len != sizeof h + n) return -1;

    job_t *j = jobs_find(id);
    if (!j || j->worker_id != w->id || j->state != JOB_RUNNING) return 0;   /* stale */
    ckpt_store(j, ntohl(h.seq), (const char *)buf + sizeof h, n);
    log_line("SCHEDULER", "Job %u checkpoint #%u saved (%u bytes, Worker %d)",
             id, j->ckpt_seq, n, w->id);
    return 0;
}

static int on_draining(conn_t *c)
{
    worker_t *w = worker_of(c);
    if (!w || w->state == W_DEAD) return -1;
    workers_set_state(w, W_DRAINING, "(drain requested by worker)");
    return 0;
}

static int on_job_done(conn_t *c, const void *buf, uint32_t len)
{
    if (c->kind != CONN_WORKER || len != sizeof(msg_job_done_t)) return -1;
    msg_job_done_t d;
    memcpy(&d, buf, sizeof d);
    d.diagnosis[MAX_DIAG_LEN - 1] = '\0';
    uint32_t id = ntohl(d.job_id), state = ntohl(d.state);

    worker_t *w = workers_by_id(c->worker_id);
    job_t *j = jobs_find(id);
    if (!w || !j || j->state != JOB_RUNNING || j->worker_id != w->id) {
        log_line("SCHEDULER", "Ignoring job report for Job %u from Worker %d", id, c->worker_id);
        return 0;
    }

    workers_release(w, j);                       /* cores and RAM go back to the pool */
    int was_preempted = j->preempting;
    j->preempting = 0;
    if (!was_preempted || state != JOB_QUEUED) j->preempt_for = 0;   /* no hold unless requeued */
    j->exit_code    = (int32_t)ntohl((uint32_t)d.exit_code);
    j->peak_ram_mb  = ntohl(d.peak_ram_mb);
    j->cpu_time_ms  = ntohl(d.cpu_time_ms);
    snprintf(j->diagnosis, sizeof j->diagnosis, "%s", d.diagnosis);

    /* Strip a trailing '.' so the event text does not end in "..". */
    size_t n = strlen(j->diagnosis);
    while (n > 0 && j->diagnosis[n - 1] == '.') j->diagnosis[--n] = '\0';

    switch (state) {
    case JOB_COMPLETED:
        job_set_state(j, JOB_COMPLETED, NULL);
        events_to_owner(j, "Job %u COMPLETED successfully.", j->id);
        events_log_end(j);
        break;
    case JOB_CANCELLED:
        if (j->cancel_by[0]) {
            char why[64];
            snprintf(why, sizeof why, "(kill sent, requested by %s)", j->cancel_by);
            job_set_state(j, JOB_CANCELLED, why);
            events_to_owner(j, "Job %u RUNNING -> CANCELLED (requested by %s).", j->id, j->cancel_by);
        } else {
            job_set_state(j, JOB_CANCELLED, NULL);
            events_to_owner(j, "Job %u CANCELLED.", j->id);
        }
        events_log_end(j);
        break;
    case JOB_QUEUED:                             /* preempted or migrated: not an attempt */
        if (j->attempts > 0) j->attempts--;
        j->worker_id = 0;
        if (was_preempted) {
            char why[64];
            snprintf(why, sizeof why, "(preempted for Job %u, no attempt used)", j->preempt_for);
            job_set_state(j, JOB_QUEUED, why);
            events_to_owner(j, "Job %u preempted by Job %u on Worker %d, moved back to QUEUED.",
                            j->id, j->preempt_for, w->id);
            break;
        }
        job_set_state(j, JOB_QUEUED, "(stopped by worker, no attempt used)");
        if (j->ckpt)
            events_to_owner(j, "Job %u stopped on Worker %d and moved back to QUEUED; it resumes from checkpoint #%u.",
                            j->id, w->id, j->ckpt_seq);
        else
            events_to_owner(j, "Job %u stopped on Worker %d and moved back to QUEUED.", j->id, w->id);
        break;
    default:                                     /* JOB_FAILED or anything unexpected */
        job_set_state(j, JOB_FAILED, NULL);
        events_to_owner(j, "Job %u FAILED. Reason: %s.", j->id,
                        j->diagnosis[0] ? j->diagnosis : "unknown");
        events_log_end(j);
        break;
    }
    sched_kick();
    return 0;
}

/* Any message from a worker proves it is alive. A worker busy sending a large burst of
 * output may delay its heartbeat, and it must not be declared dead while data is arriving. */
static void note_alive(worker_t *w, uint32_t type)
{
    w->last_hb = time(NULL);
    w->last_hb_ms = mono_ms();
    w->missed_hb = 0;
    if (w->state == W_SUSPECTED)
        workers_set_state(w, W_ALIVE, type == MSG_W_HEARTBEAT ? "(heartbeat arrived)" : "(traffic arrived)");
}

int handlers_worker_msg(conn_t *c, uint32_t type, const void *buf, uint32_t len)
{
    worker_t *w = worker_of(c);
    if (w && w->state != W_DEAD) note_alive(w, type);
    switch (type) {
    case MSG_W_REGISTER:  return on_register(c, buf, len);
    case MSG_W_HEARTBEAT: return on_heartbeat(c, buf, len);
    case MSG_W_PROGRESS:  return on_progress(c, buf, len);
    case MSG_W_JOB_DONE:  return on_job_done(c, buf, len);
    case MSG_W_DRAINING:  return on_draining(c);
    case MSG_W_CHECKPOINT: return on_checkpoint(c, buf, len);
    case MSG_W_CACHE_REPORT: return w ? transfer_on_cache_report(w, buf, len) : -1;   /* Section 13 */
    case MSG_W_CACHE_MISS:   return w ? transfer_on_cache_miss(w, buf, len) : -1;
    default:
        log_line("SCHEDULER", "Worker message type %u not handled yet", type);
        return 0;
    }
}

void handlers_worker_disconnect(conn_t *c)
{
    worker_t *w = workers_by_id(c->worker_id);
    if (!w) return;
    w->fd = -1;
    if (w->state == W_DEAD) return;
    if (w->state == W_DRAINING && w->running_jobs == 0) {
        /* A drained worker leaving is not a failure: nothing to rescue. */
        workers_set_state(w, W_DEAD, "(drained, left cleanly)");
        return;
    }
    /* Unexpected loss: SUSPECTED now, DEAD (and job rescue) when the timer runs out. */
    sched_worker_suspected(w, "(connection closed)");
}
