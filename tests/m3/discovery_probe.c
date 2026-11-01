/* TEST TOOL: calls discover_scheduler() and reports the result and timing.
 * usage: discovery_probe <discovery_port> */
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "discovery.h"

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s <udp_port>\n", argv[0]); return 2; }
    char ip[INET_ADDRSTRLEN];
    int port = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int rc = discover_scheduler(atoi(argv[1]), ip, &port);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long ms = (long)(t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    if (rc == 0) printf("found %s %d %ld\n", ip, port, ms);
    else         printf("notfound %ld\n", ms);
    return rc == 0 ? 0 : 1;
}