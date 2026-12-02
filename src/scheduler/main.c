/* Scheduler entry point (owner: M1) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "conn.h"
#include "discovery_resp.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "sched.h"

/* A port is a whole number from 1 to 65535; anything else is rejected. */
static int parse_port(const char *s)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < 1 || v > 65535) return -1;
    return (int)v;
}

static void usage(const char *prog)
{
    fprintf(stderr, "Usage: %s <port> <FIFO|PRIORITY> [-discovery-port <port>]\n", prog);
    exit(1);
}

int main(int argc, char **argv)
{
    if (argc < 3) usage(argv[0]);

    int port = parse_port(argv[1]);
    int disc_port = DEFAULT_PORT_DISC;
    if (port < 0) usage(argv[0]);

    if (strcmp(argv[2], "FIFO") == 0)          g_algo = ALGO_FIFO;
    else if (strcmp(argv[2], "PRIORITY") == 0) g_algo = ALGO_PRIORITY;
    else usage(argv[0]);

    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "-discovery-port") == 0 && i + 1 < argc) {
            disc_port = parse_port(argv[++i]);
            if (disc_port < 0) usage(argv[0]);
        } else {
            usage(argv[0]);
        }
    }

    signal(SIGPIPE, SIG_IGN);

    int lfd = tcp_listen(port);
    if (lfd < 0) { perror("tcp_listen"); return 1; }

    log_line("SCHEDULER", "Started on port %d. Algorithm: %s", port,
             g_algo == ALGO_FIFO ? "FIFO" : "PRIORITY");
    if (discovery_resp_start(disc_port, port) < 0)
        log_line("SCHEDULER", "WARNING: could not start discovery responder on UDP port %d", disc_port);
    else
        log_line("SCHEDULER", "Discovery responder listening on UDP port %d.", disc_port);
    log_line("SCHEDULER", "Listening for incoming connections...");

    conn_run(lfd);
    return 0;
}
