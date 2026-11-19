/* Client entry point (owner: M3) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "repl.h"
#include "session.h"

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);

    session_t s;
    memset(&s, 0, sizeof s);
    s.fd = -1;
    s.disc_port = DEFAULT_PORT_DISC;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-user") == 0 && i + 1 < argc) {
            snprintf(s.user, sizeof s.user, "%s", argv[++i]);
        } else if (strcmp(argv[i], "-discovery-port") == 0 && i + 1 < argc) {
            s.disc_port = atoi(argv[++i]);
        } else if (argv[i][0] != '-' && s.fb_ip == NULL && i + 1 < argc) {
            s.fb_ip = argv[i];
            s.fb_port = atoi(argv[++i]);
        } else {
            fprintf(stderr, "Usage: %s [<ip> <port>] [-user <name>] [-discovery-port <port>]\n", argv[0]);
            return 1;
        }
    }

    setvbuf(stdin, NULL, _IONBF, 0);

    if (session_connect(&s) < 0)
        return 1;
    if (session_login(&s) < 0)
        return 1;

    int rc = repl_run(&s);
    close(s.fd);
    return 0;
}