/* Connection table and poll() event loop (owner: M1) */
#ifndef SCHED_CONN_H
#define SCHED_CONN_H
#include <stdint.h>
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

/* Sends one message to every client logged in as `user`.
 * Returns how many connections it reached. */
int  conn_send_to_user(const char *user, uint32_t type, const void *payload, uint32_t len);
#endif
