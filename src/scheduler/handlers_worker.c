/* Handlers for messages sent by workers (owner: M1) */
#include <arpa/inet.h>
#include <string.h>
#include <time.h>
#include "handlers.h"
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
    w->last_hb = time(NULL);
    w->missed_hb = 0;
    if (w->state == W_SUSPECTED) workers_set_state(w, W_ALIVE, "(heartbeat arrived)");
    /* TODO week 2/3: parse the job_telemetry_t entries after the header. */
    return 0;
}

int handlers_worker_msg(conn_t *c, uint32_t type, const void *buf, uint32_t len)
{
    switch (type) {
    case MSG_W_REGISTER:  return on_register(c, buf, len);
    case MSG_W_HEARTBEAT: return on_heartbeat(c, buf, len);
    default:
        log_line("SCHEDULER", "Worker message type %u not handled yet", type);
        return 0;
    }
}

void handlers_worker_disconnect(conn_t *c)
{
    worker_t *w = workers_by_id(c->worker_id);
    if (!w) return;
    /* TODO week 3: rescue its RUNNING jobs (RUNNING -> LOST -> QUEUED). */
    workers_set_state(w, W_DEAD, "(connection closed)");
}
