#include "net.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0   
#endif

int net_read_all(int fd, void *buf, size_t n)
{
    char *p = buf;
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r == 0) return -1;
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        p += r; n -= (size_t)r;
    }
    return 0;
}

int net_write_all(int fd, const void *buf, size_t n)
{
    const char *p = buf;
    while (n > 0) {
        ssize_t w = send(fd, p, n, SEND_FLAGS);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        p += w; n -= (size_t)w;
    }
    return 0;
}

void net_no_sigpipe(int fd)
{
#ifdef SO_NOSIGPIPE
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#else
    (void)fd;
#endif
}

int send_msg(int fd, uint32_t type, const void *payload, uint32_t len)
{
    msg_hdr_t h = { htonl(type), htonl(len) };
    if (net_write_all(fd, &h, sizeof h) < 0) return -1;
    if (len && net_write_all(fd, payload, len) < 0) return -1;
    return 0;
}

/* Read and throw away n bytes. */
static int discard(int fd, uint32_t n)
{
    char tmp[1024];
    while (n > 0) {
        uint32_t k = n < sizeof tmp ? n : (uint32_t)sizeof tmp;
        if (net_read_all(fd, tmp, k) < 0) return -1;
        n -= k;
    }
    return 0;
}

int recv_msg(int fd, uint32_t *type, void *buf, uint32_t cap, uint32_t *len)
{
    msg_hdr_t h;
    if (net_read_all(fd, &h, sizeof h) < 0) return -1;
    uint32_t t = ntohl(h.type), l = ntohl(h.length);
    if (l > MAX_MSG_LEN) return -3;          /* cannot be a real frame: caller must close */
    if (l > cap) {                           /* too big for this buffer: skip it */
        if (discard(fd, l) < 0) return -1;
        return -2;
    }
    if (l && net_read_all(fd, buf, l) < 0) return -1;
    *type = t; *len = l;
    return 0;
}

int tcp_listen(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0 || listen(fd, 64) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int tcp_connect(const char *ip, int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    net_no_sigpipe(fd);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, ip, &a.sin_addr) != 1 ||
        connect(fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}