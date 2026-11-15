/* UDP discovery responder (owner: M1).
 * Runs in its own thread. It touches no scheduler state, so it needs no locks. */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "discovery.h"
#include "discovery_resp.h"

static int resp_sock = -1;
static int resp_tcp_port;

static void *resp_thread(void *arg)
{
    (void)arg;
    for (;;) {
        char buf[64];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n = recvfrom(resp_sock, buf, sizeof buf - 1, 0,
                             (struct sockaddr *)&from, &fl);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) continue;
        buf[n] = '\0';
        if (strncmp(buf, DISCOVERY_REQUEST, strlen(DISCOVERY_REQUEST)) != 0) continue;

        char reply[32];
        int m = snprintf(reply, sizeof reply, "%s %d", DISCOVERY_REPLY_PREFIX, resp_tcp_port);
        sendto(resp_sock, reply, (size_t)m, 0, (struct sockaddr *)&from, fl);
    }
    return NULL;
}

int discovery_resp_start(int discovery_port, int tcp_port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
#endif
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)discovery_port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }

    resp_sock = fd;
    resp_tcp_port = tcp_port;
    pthread_t t;
    if (pthread_create(&t, NULL, resp_thread, NULL) != 0) { close(fd); return -1; }
    pthread_detach(t);
    return 0;
}
