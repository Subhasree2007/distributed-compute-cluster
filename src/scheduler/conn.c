/* Connection table and poll() event loop (owner: M1) */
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
