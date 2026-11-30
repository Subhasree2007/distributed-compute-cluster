/* Scheduler connection and login. Owner: M3 */
#include "session.h"
#include <arpa/inet.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "discovery.h"
#include "net.h"

#define RECONNECT_DELAY_S 2

volatile sig_atomic_t g_sigint;

static void on_sigint(int sig)
{
    (void)sig;
    g_sigint = 1;
}

void session_install_sigint(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;                 /* no SA_RESTART: blocking calls return EINTR */
    sigaction(SIGINT, &sa, NULL);
}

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
            return -1;                               

        size_t n = strcspn(line, "\r\n");
        int complete = (line[n] != '\0') || feof(stdin);
        if (!complete) {                             
            int ch;                                  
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
        s->user[0] = '\0';                           
    }
    if (s->user[0] == '\0' && prompt_username(s->user, sizeof s->user) < 0)
        return -1;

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

int session_reconnect(session_t *s)
{
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    g_sigint = 0;
    for (int attempt = 1; ; attempt++) {
        if (g_sigint) {
            printf("[Client] Gave up reconnecting.\n");
            return -1;
        }
        printf("[Client] Reconnecting (attempt %d), press Ctrl+C to give up...\n", attempt);
        fflush(stdout);
        if (session_connect(s) == 0) {
            if (session_login(s) == 0)
                return 0;
            close(s->fd);
            s->fd = -1;
        }
        sleep(RECONNECT_DELAY_S);
    }
}