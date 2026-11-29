/* Handlers for messages sent by clients (owner: M1) */
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include "handlers.h"
#include "jobs.h"
#include "log.h"
#include "net.h"
#include "protocol.h"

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

static void send_ack(const conn_t *c, int32_t job_id, int32_t status)
{
    msg_submit_ack_t a = { (int32_t)htonl((uint32_t)job_id), (int32_t)htonl((uint32_t)status) };
    send_msg(c->fd, MSG_S_SUBMIT_ACK, &a, sizeof a);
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

    if (s.path[0] == '\0' || cores == 0 || ram == 0 || time_s == 0 || prio < 1 || prio > 3) {
        log_line("SCHEDULER", "Rejected invalid submit from %s", c->user);
        send_ack(c, -1, SUBMIT_INVALID);
        return 0;
    }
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
    log_line("SCHEDULER", "Job %u SUBMITTED by %s", j->id, c->user);
    send_ack(c, (int32_t)j->id, SUBMIT_OK);
    return 0;
}

int handlers_client_msg(conn_t *c, uint32_t type, const void *buf, uint32_t len)
{
    switch (type) {
    case MSG_C_LOGIN:  return on_login(c, buf, len);
    case MSG_C_SUBMIT: return on_submit(c, buf, len);
    default:
        log_line("SCHEDULER", "Client message type %u not handled yet", type);
        return 0;
    }
}

void handlers_client_disconnect(conn_t *c)
{
    log_line("SCHEDULER", "Client '%s' disconnected", c->user);
}
