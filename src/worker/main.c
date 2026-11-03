#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <arpa/inet.h>
#include "worker.h"
#include "../../common/net.h"
#include "../../common/discovery.h"
#include "../../common/log.h"

static uint32_t g_id = 0;                /* 0 until registered */

/* TODO: replace the body with the shared log_line() once log.h is available */
static void wlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void wlog(const char *fmt, ...)
{
    char comp[32], msg[512];
    if (g_id) snprintf(comp, sizeof comp, "WORKER %u", g_id);
    else      snprintf(comp, sizeof comp, "WORKER");

    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    log_line(comp, "%s", msg);
}

/* Discover (or use fallback), connect, register. Returns the socket or -1. */
static int connect_and_register(const worker_cfg_t *cfg, int cores, long ram_mb)
{
    char ip[INET_ADDRSTRLEN]; int port;

    wlog("Looking for scheduler via UDP discovery (port %d)...", cfg->discovery_port);
    disc_result_t r = resolve_scheduler(cfg->discovery_port,
                                        cfg->has_fallback ? cfg->sched_ip : NULL,
                                        cfg->sched_port, ip, &port);
    if (r == DISC_NONE) {
        fprintf(stderr, "[WORKER] ERROR: no discovery reply and no fallback address given.\n");
        exit(1);
    }
    if (r == DISC_FOUND) wlog("Scheduler found at %s:%d.", ip, port);
    else                 wlog("No discovery reply, using fallback %s:%d", ip, port);

    wlog("Connecting to scheduler at %s:%d...", ip, port);
    int fd = tcp_connect(ip, port);
    if (fd < 0) { wlog("Connection to %s:%d failed.", ip, port); return -1; }

    msg_register_t reg = { htonl(cores), htonl((uint32_t)ram_mb), htonl(cfg->gpu) };
    if (send_msg(fd, MSG_W_REGISTER, &reg, sizeof reg) < 0) { close(fd); return -1; }

    uint32_t type, len;
    msg_register_ack_t ack;
    if (recv_msg(fd, &type, &ack, sizeof ack, &len) < 0 ||
        type != MSG_S_REGISTER_ACK || len != sizeof ack) {
        wlog("Registration failed.");
        close(fd);
        return -1;
    }
    g_id = ntohl(ack.worker_id);
    wlog("Registered successfully. ID: %u. Capacity: %d Cores, %ldMB RAM, %d GPU.",
         g_id, cores, ram_mb, cfg->gpu);
    return fd;
}

/* TODO (Week 2 onward): event loop with poll(): scheduler socket, stdin (drain),
   heartbeat every HEARTBEAT_SEC, job output every 500 ms, wall-clock deadlines.
   Returns when the connection is lost. */
static void session_run(int fd)
{
    wlog("Heartbeat active. Waiting for jobs...");
    uint32_t type, len;
    static char buf[MAX_MSG_LEN];
    while (recv_msg(fd, &type, buf, sizeof buf, &len) == 0) {
        /* TODO: dispatch on type (MSG_S_ASSIGN_JOB, MSG_S_CANCEL_JOB, ...) */
    }
}

int main(int argc, char **argv)
{
    worker_cfg_t cfg;
    if (parse_args(argc, argv, &cfg) < 0) {
        fprintf(stderr, "Usage: %s [<scheduler_ip> <scheduler_port>] -cores <n> -ram <MB> "
                        "[-gpu <n>] [-discovery-port <port>]\n", argv[0]);
        return 1;
    }
    if (geteuid() != 0)
        fprintf(stderr, "[WORKER] WARNING: not running as root; jobs will run "
                        "without privilege-dropping.\n");

    if (clamp_capacity(&cfg.cores, &cfg.ram_mb) < 0) {
        fprintf(stderr, "[WORKER] ERROR: could not determine machine capacity.\n");
        return 1;
    }

    for (;;) {                                   /* reconnect loop */
        int fd = connect_and_register(&cfg, cfg.cores, cfg.ram_mb);
        if (fd >= 0) {
            session_run(fd);
            close(fd);
            wlog("Lost connection to scheduler.");
            /* TODO (Week 2): SIGKILL + waitpid all running jobs here */
            g_id = 0;                            /* must register again as a new worker */
        }
        sleep(2);
    }
}