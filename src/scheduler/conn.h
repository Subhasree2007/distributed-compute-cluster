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
    uint32_t    follow_job;           /* CONN_CLIENT: job whose logs it follows, 0 = none */
    int         worker_id;            /* CONN_WORKER */
} conn_t;

/* Runs forever: accepts connections, dispatches messages, calls sched_tick(). */
void conn_run(int listen_fd);

/* Sends one message to every client logged in as `user`.
 * Returns how many connections it reached. */
int  conn_send_to_user(const char *user, uint32_t type, const void *payload, uint32_t len);

/* Streams output to one client as MSG_S_LOG_DATA, in chunks. flags may hold LOG_END. */
void conn_send_log(const conn_t *c, uint32_t job_id, const char *data, uint32_t len, uint32_t flags);

/* Sends output to every client following job_id. With LOG_END they stop following. */
void conn_forward_log(uint32_t job_id, const char *data, uint32_t len, uint32_t flags);

/* Closes a connection by its socket (used when a worker is declared dead). */
void conn_close_fd(int fd);
#endif
