/* Handlers for messages sent by clients (owner: M1) */
#include <arpa/inet.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "cron.h"
#include "deps.h"
#include "events.h"
#include "handlers.h"
#include "jobs.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "sched.h"
#include "transfer.h"
#include "workers.h"

static void send_reply(const conn_t *c, int ok, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static void send_reply(const conn_t *c, int ok, const char *fmt, ...)
{
    msg_reply_t r;
    memset(&r, 0, sizeof r);
    r.ok = (int32_t)htonl((uint32_t)ok);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r.text, sizeof r.text, fmt, ap);
    va_end(ap);
    send_msg(c->fd, MSG_S_REPLY, &r, sizeof r);
}

static void send_ack(const conn_t *c, int32_t job_id, int32_t status)
{
    msg_submit_ack_t a = { (int32_t)htonl((uint32_t)job_id), (int32_t)htonl((uint32_t)status) };
    send_msg(c->fd, MSG_S_SUBMIT_ACK, &a, sizeof a);
}

static int on_login(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_login_t) || c->kind != CONN_UNKNOWN) return -1;
    msg_login_t l;
    memcpy(&l, buf, sizeof l);
    l.username[MAX_USERNAME - 1] = '\0';
    snprintf(c->user, sizeof c->user, "%s", l.username);
    c->kind = CONN_CLIENT;
    log_line("SCHEDULER", "Client '%s' logged in", c->user);
    return 0;
}

static int on_submit(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_submit_t)) return -1;
    if (c->kind != CONN_CLIENT) { send_ack(c, -1, SUBMIT_INVALID); return 0; }

    msg_submit_t s;
    memcpy(&s, buf, sizeof s);
    s.path[MAX_PATH_LEN - 1] = '\0';
    uint32_t cores = ntohl(s.cores), ram = ntohl(s.ram_mb), time_s = ntohl(s.time_s);
    uint32_t prio = ntohl(s.prio), gpu = ntohl(s.gpu);
    uint32_t ndeps = ntohl(s.ndeps), every = ntohl(s.every_s);

    if (s.path[0] == '\0' || cores == 0 || ram == 0 || time_s == 0 || prio < 1 || prio > 3 ||
        ndeps > MAX_SUBMIT_DEPS) {
        log_line("SCHEDULER", "Rejected invalid submit from %s", c->user);
        send_ack(c, -1, SUBMIT_INVALID);
        return 0;
    }
    if (every > 0) {                                  /* Section 12: a template, not a job */
        if (ndeps > 0) {
            log_line("SCHEDULER", "Rejected submit from %s: -every cannot be combined with -depends-on", c->user);
            send_ack(c, -1, SUBMIT_INVALID);
            return 0;
        }
        uint32_t tid = cron_register(c->user, s.path, cores, ram, gpu, time_s, prio,
                                     ntohl(s.preemptible) ? 1 : 0, ntohl(s.group_id), every);
        send_ack(c, tid ? (int32_t)tid : -1, tid ? SUBMIT_OK_CRON : SUBMIT_INTERNAL);
        return 0;
    }
    uint32_t dep_ids[MAX_DEPS];                       /* Section 8 */
    int ndep_ids = 0;
    int derr = deps_resolve(c->user, s.deps, ndeps, dep_ids, &ndep_ids);
    if (derr) { send_ack(c, -1, derr); return 0; }
    if (jobs_queued_count() >= QUEUE_CAP) {
        log_line("SCHEDULER", "Submit from %s rejected: queue full (%d jobs)", c->user, QUEUE_CAP);
        send_ack(c, -1, SUBMIT_QUEUE_FULL);
        return 0;
    }
    job_t *j = jobs_create(c->user, s.path, cores, ram, gpu, time_s, prio);
    if (!j) {
        log_line("SCHEDULER", "Submit from %s rejected: job table full", c->user);
        send_ack(c, -1, SUBMIT_INTERNAL);
        return 0;
    }
    j->preemptible = ntohl(s.preemptible) ? 1 : 0;
    j->group_id = ntohl(s.group_id);
    deps_attach(j, dep_ids, ndep_ids);
    transfer_prepare_job(j);                          /* hash the binary (Section 13) */
    log_line("SCHEDULER", "Job %u SUBMITTED by %s", j->id, c->user);
    send_ack(c, (int32_t)j->id, SUBMIT_OK);
    sched_kick();
    return 0;
}

static int on_nodes(conn_t *c)
{
    static uint8_t out[sizeof(msg_nodes_t) + MAX_WORKERS * sizeof(msg_node_t)]
        __attribute__((aligned(8)));
    msg_node_t *nodes = (msg_node_t *)(out + sizeof(msg_nodes_t));
    uint32_t n = 0;
    for (int i = 0; i < MAX_WORKERS; i++) {
        worker_t *w = workers_slot(i);
        if (!w) continue;
        msg_node_t *e = &nodes[n++];
        e->worker_id   = htonl((uint32_t)w->id);
        e->state       = htonl((uint32_t)w->state);
        e->total_cores = htonl(w->total_cores);  e->free_cores = htonl(w->free_cores);
        e->total_ram   = htonl(w->total_ram);    e->free_ram   = htonl(w->free_ram);
        e->total_gpu   = htonl(w->total_gpu);    e->free_gpu   = htonl(w->free_gpu);
        e->running_jobs = htonl((uint32_t)w->running_jobs);
    }
    msg_nodes_t h = { htonl(n) };
    memcpy(out, &h, sizeof h);
    return send_msg(c->fd, MSG_S_NODES, out, (uint32_t)(sizeof h + n * sizeof(msg_node_t))) < 0 ? -1 : 0;
}

static int on_status(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_job_ref_t)) return -1;
    msg_job_ref_t r;
    memcpy(&r, buf, sizeof r);
    job_t *j = jobs_find(ntohl(r.job_id));

    msg_status_t s;
    memset(&s, 0, sizeof s);
    if (j) {
        s.found = htonl(1);
        s.job_id = htonl(j->id);
        s.state = htonl((uint32_t)j->state);
        s.worker_id = htonl((uint32_t)(j->worker_id > 0 ? j->worker_id : 0));
        s.attempts = htonl((uint32_t)j->attempts);
        s.prio = htonl(j->prio);
        s.cores = htonl(j->cores); s.ram_mb = htonl(j->ram_mb);
        s.gpu = htonl(j->gpu);     s.time_s = htonl(j->time_s);
        s.cur_ram_mb = htonl(j->cur_ram_mb);
        s.page_faults = htonl(j->page_faults);
        s.cpu_time_ms = htonl(j->cpu_time_ms);
        s.peak_ram_mb = htonl(j->peak_ram_mb);
        s.exit_code = (int32_t)htonl((uint32_t)j->exit_code);
        snprintf(s.user, sizeof s.user, "%s", j->user);
        snprintf(s.path, sizeof s.path, "%s", j->path);
        snprintf(s.diagnosis, sizeof s.diagnosis, "%s", j->diagnosis);
        if (j->ckpt) {
            s.ckpt_seq   = htonl(j->ckpt_seq);
            s.ckpt_size  = htonl(j->ckpt_len);
            s.ckpt_age_s = htonl((uint32_t)(time(NULL) - j->ckpt_at));
        }
    }
    return send_msg(c->fd, MSG_S_STATUS, &s, sizeof s) < 0 ? -1 : 0;
}

static int on_cancel(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_job_ref_t) || c->kind != CONN_CLIENT) return -1;
    msg_job_ref_t r;
    memcpy(&r, buf, sizeof r);
    uint32_t id = ntohl(r.job_id);
    job_t *j = jobs_find(id);
    if (!j) { send_reply(c, 0, "No such job: %u", id); return 0; }

    if (j->state == JOB_QUEUED || j->state == JOB_WAITING) {
        const char *old = job_state_name(j->state);
        char why[64];
        snprintf(why, sizeof why, "(requested by %s)", c->user);
        job_set_state(j, JOB_CANCELLED, why);
        events_to_owner(j, "Job %u %s -> CANCELLED (requested by %s).", id, old, c->user);
        events_log_end(j);
        send_reply(c, 1, "Job %u cancelled.", id);
    } else if (j->state == JOB_RUNNING) {
        if (j->cancel_by[0]) {
            send_reply(c, 1, "Cancel already requested for Job %u.", id);
            return 0;
        }
        snprintf(j->cancel_by, sizeof j->cancel_by, "%s", c->user);
        worker_t *w = workers_by_id(j->worker_id);
        msg_cancel_job_t m = { htonl(id) };
        if (w && w->fd >= 0 && send_msg(w->fd, MSG_S_CANCEL_JOB, &m, sizeof m) == 0) {
            log_line("SCHEDULER", "Job %u kill sent to Worker %d, requested by %s", id, w->id, c->user);
            send_reply(c, 1, "Cancel sent for Job %u (Worker %d).", id, w->id);
        } else {
            log_line("SCHEDULER", "Job %u cancel requested by %s, worker unreachable", id, c->user);
            send_reply(c, 1, "Cancel requested for Job %u; its worker is unreachable.", id);
        }
    } else {
        send_reply(c, 0, "Job %u is already %s.", id, job_state_name(j->state));
    }
    sched_kick();
    return 0;
}

/* migrate <id> (14): the worker sends the job SIGTERM, then SIGKILL 2 s later,
 * and reports it back as QUEUED; the pass then starts it on another worker,
 * which resumes it from its newest checkpoint. */
static int on_migrate(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_job_ref_t) || c->kind != CONN_CLIENT) return -1;
    msg_job_ref_t r;
    memcpy(&r, buf, sizeof r);
    uint32_t id = ntohl(r.job_id);
    job_t *j = jobs_find(id);
    if (!j) { send_reply(c, 0, "No such job: %u", id); return 0; }
    if (j->state != JOB_RUNNING) {
        send_reply(c, 0, "Job %u is %s, not RUNNING: nothing to migrate.", id, job_state_name(j->state));
        return 0;
    }
    if (j->excluded_worker == j->worker_id) {
        send_reply(c, 1, "Migration already requested for Job %u.", id);
        return 0;
    }
    worker_t *w = workers_by_id(j->worker_id);
    msg_cancel_job_t m = { htonl(id) };
    if (!w || w->fd < 0 || send_msg(w->fd, MSG_S_MIGRATE_JOB, &m, sizeof m) < 0) {
        send_reply(c, 0, "Job %u: its worker is unreachable, cannot migrate.", id);
        return 0;
    }
    j->excluded_worker = w->id;                  /* the next start avoids this worker */
    log_line("SCHEDULER", "Job %u migrate requested by %s: stopping it on Worker %d",
             id, c->user, w->id);
    if (j->ckpt)
        send_reply(c, 1, "Migrating Job %u off Worker %d. It will resume from checkpoint #%u.",
                   id, w->id, j->ckpt_seq);
    else
        send_reply(c, 1, "Migrating Job %u off Worker %d. It has no checkpoint yet, so it restarts from the beginning.",
                   id, w->id);
    return 0;
}

static int on_logs(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_logs_req_t) || c->kind != CONN_CLIENT) return -1;
    msg_logs_req_t r;
    memcpy(&r, buf, sizeof r);
    uint32_t id = ntohl(r.job_id);
    int follow = ntohl(r.follow) != 0;
    job_t *j = jobs_find(id);
    if (!j) { send_reply(c, 0, "No such job: %u", id); return 0; }

    static char tail[JOB_OUTPUT_CAP];
    uint32_t n = jobs_output_copy(j, tail, sizeof tail);
    int finished = job_is_done(j->state);
    int end = !follow || finished;

    if (follow) log_line("SCHEDULER", "Client '%s' following Job %u logs", c->user, id);
    conn_send_log(c, id, tail, n, end ? LOG_END : 0);
    c->follow_job = end ? 0 : id;
    return 0;
}

static int on_logs_stop(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_job_ref_t)) return -1;
    msg_job_ref_t r;
    memcpy(&r, buf, sizeof r);
    if (c->follow_job == ntohl(r.job_id)) c->follow_job = 0;
    return 0;
}

static int on_cancel_cron(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_cron_ref_t) || c->kind != CONN_CLIENT) return -1;
    msg_cron_ref_t r;
    memcpy(&r, buf, sizeof r);
    char text[MAX_EVENT_LEN];
    int ok = cron_cancel(ntohl(r.template_id), c->user, text, sizeof text);
    send_reply(c, ok, "%s", text);
    return 0;
}

int handlers_client_msg(conn_t *c, uint32_t type, const void *buf, uint32_t len)
{
    switch (type) {
    case MSG_C_LOGIN:     return on_login(c, buf, len);
    case MSG_C_SUBMIT:    return on_submit(c, buf, len);
    case MSG_C_NODES:     return on_nodes(c);
    case MSG_C_STATUS:    return on_status(c, buf, len);
    case MSG_C_CANCEL:    return on_cancel(c, buf, len);
    case MSG_C_LOGS:      return on_logs(c, buf, len);
    case MSG_C_LOGS_STOP: return on_logs_stop(c, buf, len);
    case MSG_C_CRONS:       return cron_send_list(c->fd) < 0 ? -1 : 0;
    case MSG_C_CANCEL_CRON: return on_cancel_cron(c, buf, len);
    case MSG_C_MIGRATE:     return on_migrate(c, buf, len);
    default:
        log_line("SCHEDULER", "Client message type %u not handled yet", type);
        return 0;
    }
}

void handlers_client_disconnect(conn_t *c)
{
    log_line("SCHEDULER", "Client '%s' disconnected", c->user);
}
