#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "discovery.h"
#include "log.h"
#include "net.h"
#include "protocol.h"

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);

    const char *user = NULL;       
    const char *cli_ip = NULL;     /* fallback address, NULL if not given        */
    int cli_port = 0;
    int disc_port = 9999;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-user") == 0 && i + 1 < argc) {
            user = argv[++i];
        } else if (strcmp(argv[i], "-discovery-port") == 0 && i + 1 < argc) {
            disc_port = atoi(argv[++i]);
        } else if (argv[i][0] != '-' && cli_ip == NULL && i + 1 < argc) {
            cli_ip = argv[i];
            cli_port = atoi(argv[++i]);
        } else {
            fprintf(stderr, "Usage: %s [<ip> <port>] [-user <name>] [-discovery-port <port>]\n", argv[0]);
            return 1;
        }
    }
    (void)user;   

    char ip[INET_ADDRSTRLEN];
    int port;
    printf("[Client] Looking for scheduler via UDP discovery (port %d)...\n", disc_port);
    switch (resolve_scheduler(disc_port, cli_ip, cli_port, ip, &port)) {
    case DISC_FOUND:
        printf("[Client] Scheduler found at %s:%d.\n", ip, port);
        break;
    case DISC_FALLBACK:
        printf("[Client] No discovery reply, using fallback %s:%d\n", ip, port);
        break;
    case DISC_NONE:
        fprintf(stderr, "[Client] No scheduler found and no fallback given.\n");
        return 1;
    }

    int fd = tcp_connect(ip, port);
    if (fd < 0) {
        fprintf(stderr, "[Client] Could not connect to %s:%d\n", ip, port);
        return 1;
    }
    printf("[Client] Connected to Scheduler.\n");
    
    return 0;
}