/* Handlers for messages sent by workers (owner: M1) */
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "events.h"
#include "handlers.h"
#include "jobs.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "workers.h"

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

    msg_register_ack_t ack = { htonl((uint32_t)w->id) };
    if (send_msg(c->fd, MSG_S_REGISTER_ACK, &ack, sizeof ack) < 0) return -1;
    log_line("SCHEDULER", "Worker %d connected. Cores: %u, RAM: %uMB, GPU: %u",
             w->id, cores, ram, gpu);
    return 0;
}

static int on_heartbeat(conn_t *c, const void *buf, uint32_t len)
{
    if (c->kind != CONN_WORKER || len < sizeof(msg_heartbeat_t)) return -1;
    worker_t *w = workers_by_id(c->worker_id);
    if (!w) return -1;
    msg_heartbeat_t hb;
    memcpy(&hb, buf, sizeof hb);
    w->cpu_load = ntohl(hb.cpu_load_pct);
    if (w->cpu_load > 100) w->cpu_load = 100;
    w->last_hb = time(NULL);
    w->missed_hb = 0;
    if (w->state == W_SUSPECTED) workers_set_state(w, W_ALIVE, "(heartbeat arrived)");
    /* TODO (5D): parse the job_telemetry_t entries after the header. */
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
        break;
    case JOB_CANCELLED:
        job_set_state(j, JOB_CANCELLED, NULL);
        events_to_owner(j, "Job %u CANCELLED.", j->id);
        break;
    case JOB_QUEUED:                             /* preempted or migrated: not an attempt */
        if (j->attempts > 0) j->attempts--;
        j->worker_id = 0;
        job_set_state(j, JOB_QUEUED, "(stopped by worker, no attempt used)");
        events_to_owner(j, "Job %u stopped on Worker %d and moved back to QUEUED.", j->id, w->id);
        break;
    default:                                     /* JOB_FAILED or anything unexpected */
        job_set_state(j, JOB_FAILED, NULL);
        events_to_owner(j, "Job %u FAILED. Reason: %s.", j->id,
                        j->diagnosis[0] ? j->diagnosis : "unknown");
        break;
    }
    return 0;
}

int handlers_worker_msg(conn_t *c, uint32_t type, const void *buf, uint32_t len)
{
    switch (type) {
    case MSG_W_REGISTER:  return on_register(c, buf, len);
    case MSG_W_HEARTBEAT: return on_heartbeat(c, buf, len);
    case MSG_W_JOB_DONE:  return on_job_done(c, buf, len);
    default:
        log_line("SCHEDULER", "Worker message type %u not handled yet", type);
        return 0;
    }
}

void handlers_worker_disconnect(conn_t *c)
{
    worker_t *w = workers_by_id(c->worker_id);
    if (!w) return;
    /* TODO (4C): rescue its RUNNING jobs (RUNNING -> LOST -> QUEUED). */
    workers_set_state(w, W_DEAD, "(connection closed)");
}
