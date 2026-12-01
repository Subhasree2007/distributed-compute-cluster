#ifndef NET_H
#define NET_H
#include <stddef.h>
#include <stdint.h>
#include "protocol.h"

int net_read_all(int fd, void *buf, size_t n);          /* 0 ok, -1 error/EOF */
int net_write_all(int fd, const void *buf, size_t n);   /* 0 ok, -1 error */

int send_msg(int fd, uint32_t type, const void *payload, uint32_t len);
/* 0 ok, -1 error/EOF, -2 payload too big for cap or MAX_MSG_LEN */
int recv_msg(int fd, uint32_t *type, void *buf, uint32_t cap, uint32_t *len);

void net_no_sigpipe(int fd);

int tcp_listen(int port);                        
int tcp_connect(const char *ip, int port);       
#endif