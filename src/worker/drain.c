#include <signal.h>
#include <string.h>
#include <unistd.h>
#include "worker.h"

static volatile sig_atomic_t g_sigint = 0;

static void on_sigint(int s) { (void)s; g_sigint = 1; }

/* No SA_RESTART, so poll() returns EINTR and the loop notices at once. */
void drain_init(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
}

int drain_signalled(void) { return g_sigint; }

/* Reads from stdin (fd 0). Returns 1 if a line equal to "drain" was typed,
 * 0 for anything else, -1 on EOF/error (caller must stop polling stdin). */
int drain_read_stdin(void)
{
    char buf[128];
    ssize_t n = read(STDIN_FILENO, buf, sizeof buf - 1);
    if (n <= 0) return -1;
    buf[n] = '\0';
    for (char *line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        while (*line == ' ' || *line == '\t' || *line == '\r') line++;
        size_t l = strlen(line);
        while (l && (line[l-1] == ' ' || line[l-1] == '\t' || line[l-1] == '\r')) line[--l] = '\0';
        if (strcmp(line, "drain") == 0) return 1;
    }
    return 0;
}