/* UDP broadcast discovery, client side (workers and clients). Owner: M3 */
#include "discovery.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* Send discovery requests to broadcast and localhost.
 * Ignore send errors and let the request time out.
 */
static void send_probe(int fd, int port)
{
    static const char *dests[] = { "255.255.255.255", "127.0.0.1" };
    for (size_t i = 0; i < sizeof dests / sizeof dests[0]; i++) {
        struct sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_port = htons((uint16_t)port);
        inet_pton(AF_INET, dests[i], &a.sin_addr);
        sendto(fd, DISCOVERY_REQUEST, strlen(DISCOVERY_REQUEST), 0,
               (struct sockaddr *)&a, sizeof a);
    }
}

/* "SCHEDULER <port>" -> port. Returns 0 if valid, -1 otherwise. */
static int parse_reply(const char *buf, int *tcp_port)
{
    size_t plen = strlen(DISCOVERY_REPLY_PREFIX);
    if (strncmp(buf, DISCOVERY_REPLY_PREFIX, plen) != 0 || buf[plen] != ' ')
        return -1;
    char *end;
    long p = strtol(buf + plen + 1, &end, 10);
    if (end == buf + plen + 1 || p < 1 || p > 65535)
        return -1;
    *tcp_port = (int)p;
    return 0;
}

/* Wait for a valid reply until the timeout expires.
 * Ignore invalid messages without resetting the timer.
 */
static int wait_for_reply(int fd, int timeout_ms, char *ip_out, int *port_out)
{
    long deadline = now_ms() + timeout_ms;
    for (;;) {
        long left = deadline - now_ms();
        if (left <= 0)
            return -1;

        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(fd, &rs);
        struct timeval tv;
        tv.tv_sec = left / 1000;
        tv.tv_usec = (left % 1000) * 1000;

        int r = select(fd + 1, &rs, NULL, NULL, &tv);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0)
            return -1;                       /* timed out */

        char buf[64];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n = recvfrom(fd, buf, sizeof buf - 1, 0,
                             (struct sockaddr *)&from, &fl);
        if (n <= 0)
            continue;
        buf[n] = '\0';

        int port;
        if (parse_reply(buf, &port) < 0)
            continue;                        /* not ours, keep waiting */

        inet_ntop(AF_INET, &from.sin_addr, ip_out, INET_ADDRSTRLEN);
        *port_out = port;
        return 0;
    }
}

int discover_scheduler(int discovery_port, char *ip_out, int *port_out)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;

    int on = 1;                              /* required to send to broadcast */
    if (setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof on) < 0) {
        close(fd);
        return -1;
    }

    int rc = -1;
    for (int attempt = 0; attempt < DISCOVERY_ATTEMPTS && rc < 0; attempt++) {
        send_probe(fd, discovery_port);
        rc = wait_for_reply(fd, DISCOVERY_WAIT_MS, ip_out, port_out);
    }
    close(fd);
    return rc;
}

disc_result_t resolve_scheduler(int discovery_port,
                                const char *fb_ip, int fb_port,
                                char *ip_out, int *port_out)
{
    if (discover_scheduler(discovery_port, ip_out, port_out) == 0)
        return DISC_FOUND;
    if (fb_ip != NULL && fb_port > 0) {
        snprintf(ip_out, INET_ADDRSTRLEN, "%s", fb_ip);
        *port_out = fb_port;
        return DISC_FALLBACK;
    }
    return DISC_NONE;
}