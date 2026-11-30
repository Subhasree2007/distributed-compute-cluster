/* Connection table and poll() event loop (owner: M1) */
#include <arpa/inet.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include "conn.h"
#include "handlers.h"
#include "log.h"
#include "net.h"
#include "sched.h"

#define MAX_CONNS 256
#define LOG_CHUNK 32768

static conn_t        conns[MAX_CONNS];
static struct pollfd pfds[MAX_CONNS + 1];     /* pfds[0] = listener, pfds[i+1] = conns[i] */
static int           nconns;
static uint8_t       rxbuf[MAX_MSG_LEN] __attribute__((aligned(8)));

static void conn_remove(int i)
{
    conn_t *c = &conns[i];
    if (c->kind == CONN_WORKER)      handlers_worker_disconnect(c);
    else if (c->kind == CONN_CLIENT) handlers_client_disconnect(c);
    close(c->fd);
    conns[i]    = conns[nconns - 1];
    pfds[i + 1] = pfds[nconns];
    nconns--;
}

static void accept_new(int lfd)
{
    int fd = accept(lfd, NULL, NULL);
    if (fd < 0) return;
    if (nconns >= MAX_CONNS) { close(fd); return; }
    conns[nconns] = (conn_t){ .fd = fd, .kind = CONN_UNKNOWN };
    pfds[nconns + 1] = (struct pollfd){ .fd = fd, .events = POLLIN };
    nconns++;
}

/* 0 = keep, -1 = close. */
static int handle_conn(int i)
{
    conn_t *c = &conns[i];
    uint32_t type, len;
    if (recv_msg(c->fd, &type, rxbuf, sizeof rxbuf, &len) < 0) return -1;
    if (type >= 300) return handlers_worker_msg(c, type, rxbuf, len);
    if (type >= 100 && type < 200) return handlers_client_msg(c, type, rxbuf, len);
    log_line("SCHEDULER", "Unknown message type %u, closing connection", type);
    return -1;
}

int conn_send_to_user(const char *user, uint32_t type, const void *payload, uint32_t len)
{
    int reached = 0;
    for (int i = 0; i < nconns; i++) {
        if (conns[i].kind != CONN_CLIENT || strcmp(conns[i].user, user) != 0) continue;
        if (send_msg(conns[i].fd, type, payload, len) == 0) reached++;
    }
    return reached;
}

void conn_send_log(const conn_t *c, uint32_t job_id, const char *data, uint32_t len, uint32_t flags)
{
    static uint8_t buf[sizeof(msg_log_data_t) + LOG_CHUNK] __attribute__((aligned(8)));
    if (len == 0 && !(flags & LOG_END)) return;
    do {
        uint32_t n = len > LOG_CHUNK ? LOG_CHUNK : len;
        int last = (len - n) == 0;
        msg_log_data_t h = { htonl(job_id), htonl(n), htonl(last ? flags : 0) };
        memcpy(buf, &h, sizeof h);
        if (n) memcpy(buf + sizeof h, data, n);
        if (send_msg(c->fd, MSG_S_LOG_DATA, buf, (uint32_t)sizeof h + n) < 0) return;
        data += n;
        len  -= n;
    } while (len > 0);
}

void conn_forward_log(uint32_t job_id, const char *data, uint32_t len, uint32_t flags)
{
    for (int i = 0; i < nconns; i++) {
        if (conns[i].kind != CONN_CLIENT || conns[i].follow_job != job_id) continue;
        conn_send_log(&conns[i], job_id, data, len, flags);
        if (flags & LOG_END) conns[i].follow_job = 0;
    }
}

void conn_close_fd(int fd)
{
    for (int i = 0; i < nconns; i++) {
        if (conns[i].fd == fd) { conn_remove(i); return; }
    }
}

void conn_run(int lfd)
{
    pfds[0] = (struct pollfd){ .fd = lfd, .events = POLLIN };
    for (;;) {
        int n = poll(pfds, (nfds_t)(nconns + 1), 500);   /* wake twice a second at least */
        if (n > 0) {
            if (pfds[0].revents & POLLIN) accept_new(lfd);
            for (int i = 0; i < nconns; ) {
                if (pfds[i + 1].revents & (POLLIN | POLLHUP | POLLERR)) {
                    if (handle_conn(i) < 0) { conn_remove(i); continue; }
                }
                i++;
            }
        }
        sched_tick();
    }
}
