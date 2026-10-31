/* Scheduler entry point (owner: M1) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include "log.h"
#include "protocol.h"

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <port> <FIFO|PRIORITY> [-discovery-port <port>]\n", argv[0]);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    log_line("SCHEDULER", "Started on port %d. Algorithm: %s (stub)", atoi(argv[1]), argv[2]);
    return 0;
}
