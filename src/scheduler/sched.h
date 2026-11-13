/* Scheduling core (owner: M1) */
#ifndef SCHED_SCHED_H
#define SCHED_SCHED_H
#include "protocol.h"

extern sched_algo_t g_algo;

/* Called at least twice a second from the event loop. */
void sched_tick(void);
#endif
