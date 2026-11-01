/* TEST TOOL, not the real responder (that is M1's src/scheduler/discovery_resp.c).
 * usage: fake_responder <discovery_port> <tcp_port> [ignore_ms]
 * ignore_ms: stay silent for this long after the FIRST request arrives, to test retries. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include "discovery.h"

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s <udp_port> <tcp_port> [ignore_ms]\n", argv[0]); return 1; }
    int udp = atoi(argv[1]), tcp = atoi(argv[2]);
    long ignore_ms = argc > 3 ? atol(argv[3]) : 0;

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
#ifdef SO_REUSEPORT
    setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof on);
#endif
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)udp);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) { perror("bind"); return 1; }
    printf("fake responder on UDP %d, replying tcp %d, silent for first %ld ms\n", udp, tcp, ignore_ms);
    fflush(stdout);

    long first = -1;
    int seen = 0;
    for (;;) {
        char buf[64];
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        ssize_t n = recvfrom(fd, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) continue;
        buf[n] = '\0';
        if (strcmp(buf, DISCOVERY_REQUEST) != 0) continue;
        if (first < 0) first = now_ms();
        seen++;
        if (now_ms() - first < ignore_ms) { printf("ignoring request #%d\n", seen); fflush(stdout); continue; }
        char reply[64];
        int len = snprintf(reply, sizeof reply, "%s %d", DISCOVERY_REPLY_PREFIX, tcp);
        sendto(fd, reply, (size_t)len, 0, (struct sockaddr *)&from, fl);
        printf("replied to request #%d\n", seen); fflush(stdout);
    }
}