/* Message handlers (owner: M1).
 * Each returns 0 to keep the connection, -1 to close it. */
#ifndef SCHED_HANDLERS_H
#define SCHED_HANDLERS_H
#include <stdint.h>
#include "conn.h"

int  handlers_worker_msg(conn_t *c, uint32_t type, const void *buf, uint32_t len);
void handlers_worker_disconnect(conn_t *c);
int  handlers_client_msg(conn_t *c, uint32_t type, const void *buf, uint32_t len);
void handlers_client_disconnect(conn_t *c);
#endif
