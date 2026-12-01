/* Client entry point (owner: M3) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "repl.h"
#include "session.h"

static int parse_port(const char *s)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0' || v < 1 || v > 65535)
        return -1;
    return (int)v;
}

int main(int argc, char **argv)
{
    signal(SIGPIPE, SIG_IGN);
    session_install_sigint();

    session_t s;
    memset(&s, 0, sizeof s);
    s.fd = -1;
    s.disc_port = DEFAULT_PORT_DISC;

   for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-user") == 0 && i + 1 < argc) {
            snprintf(s.user, sizeof s.user, "%s", argv[++i]);
        } else if (strcmp(argv[i], "-discovery-port") == 0 && i + 1 < argc) {
            s.disc_port = parse_port(argv[++i]);
            if (s.disc_port < 0) {
                fprintf(stderr, "[Client] Invalid discovery port '%s'.\n", argv[i]);
                return 1;
            }
        } else if (argv[i][0] != '-' && s.fb_ip == NULL && i + 1 < argc) {
            s.fb_ip = argv[i];
            s.fb_port = parse_port(argv[++i]);
            if (s.fb_port < 0) {
                fprintf(stderr, "[Client] Invalid scheduler port '%s'.\n", argv[i]);
                return 1;
            }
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
    if (s.fd >= 0)
        close(s.fd);
    return rc;
}