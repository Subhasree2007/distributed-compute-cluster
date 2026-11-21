/* Scheduler connection and login. Owner: M3 */
#include "session.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include "discovery.h"
#include "net.h"

int username_valid(const char *s)
{
    size_t n = strlen(s);
    if (n < 1 || n > MAX_USERNAME - 1)
        return 0;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok)
            return 0;
    }
    return 1;
}

int prompt_username(char *out, size_t cap)
{
    char line[256];
    for (;;) {
        printf("Username: ");
        fflush(stdout);
        if (fgets(line, sizeof line, stdin) == NULL)
            return -1;                               /* EOF / Ctrl+D */

        size_t n = strcspn(line, "\r\n");
        int complete = (line[n] != '\0') || feof(stdin);
        if (!complete) {                             /* line longer than buffer: */
            int ch;                                  /* throw away the rest      */
            while ((ch = getchar()) != '\n' && ch != EOF)
                ;
        }
        line[n] = '\0';

        if (complete && username_valid(line)) {
            snprintf(out, cap, "%s", line);
            return 0;
        }
        printf("Invalid username: use 1 to 31 characters from letters, digits, _ - .\n");
    }
}

int session_connect(session_t *s)
{
    char ip[INET_ADDRSTRLEN];
    int port;

    printf("[Client] Looking for scheduler via UDP discovery (port %d)...\n", s->disc_port);
    switch (resolve_scheduler(s->disc_port, s->fb_ip, s->fb_port, ip, &port)) {
    case DISC_FOUND:
        printf("[Client] Scheduler found at %s:%d.\n", ip, port);
        break;
    case DISC_FALLBACK:
        printf("[Client] No discovery reply, using fallback %s:%d\n", ip, port);
        break;
    case DISC_NONE:
        fprintf(stderr, "[Client] No scheduler found and no fallback given.\n");
        return -1;
    }

    s->fd = tcp_connect(ip, port);
    if (s->fd < 0) {
        fprintf(stderr, "[Client] Could not connect to %s:%d\n", ip, port);
        return -1;
    }
    printf("[Client] Connected to Scheduler.\n");
    return 0;
}

int session_login(session_t *s)
{
    if (s->user[0] != '\0' && !username_valid(s->user)) {
        fprintf(stderr, "[Client] Invalid username '%s'.\n", s->user);
        s->user[0] = '\0';                           /* fall back to the prompt */
    }
    if (s->user[0] == '\0' && prompt_username(s->user, sizeof s->user) < 0)
        return -1;

    /* The scheduler requires exactly sizeof(msg_login_t) bytes, so always send
     * the full zero-padded struct, never just strlen(name)+1 bytes. */
    msg_login_t l;
    memset(&l, 0, sizeof l);
    snprintf(l.username, sizeof l.username, "%s", s->user);

    if (send_msg(s->fd, MSG_C_LOGIN, &l, sizeof l) < 0) {
        fprintf(stderr, "[Client] Failed to send login.\n");
        return -1;
    }
    printf("Logged in as %s.\n", s->user);
    return 0;
}