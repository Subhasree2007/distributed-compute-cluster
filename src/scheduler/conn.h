/* Connection table and poll() event loop (owner: M1) */
#ifndef SCHED_CONN_H
#define SCHED_CONN_H
#include "protocol.h"

typedef enum { CONN_UNKNOWN, CONN_WORKER, CONN_CLIENT } conn_kind_t;

typedef struct {
    int         fd;
    conn_kind_t kind;
    char        user[MAX_USERNAME];   /* CONN_CLIENT */
    int         worker_id;            /* CONN_WORKER */
} conn_t;

/* Runs forever: accepts connections, dispatches messages, calls sched_tick(). */
void conn_run(int listen_fd);
#endif
