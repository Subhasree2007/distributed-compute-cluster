/* UDP discovery responder (owner: M1) */
#ifndef SCHED_DISCOVERY_RESP_H
#define SCHED_DISCOVERY_RESP_H
/* Starts a background thread answering "DISCOVER" with "SCHEDULER <tcp_port>".
 * Returns 0 on success, -1 if the UDP socket could not be bound. */
int discovery_resp_start(int discovery_port, int tcp_port);
#endif
