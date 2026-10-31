/* Worker entry point (owner: M2) */
#include <signal.h>
#include <stdio.h>
#include "log.h"
#include "protocol.h"

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "Usage: %s [<sched_ip> <sched_port>] -cores <n> -ram <MB> [-gpu <n>] [-discovery-port <p>]\n", argv[0]);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    log_line("WORKER", "Started (stub)");
    return 0;
}
