/* Scheduling core (owner: M1) */
#ifndef SCHED_SCHED_H
#define SCHED_SCHED_H
#include "protocol.h"
#include "workers.h"

extern sched_algo_t g_algo;

/* Called from the event loop after every wake-up (at least twice a second):
 * heartbeat timeouts, then a scheduling pass when something changed. */
void sched_tick(void);

/* Something relevant happened (submit, job done, worker available, heartbeat):
 * run a scheduling pass on the next tick. */
void sched_kick(void);

/* ALIVE -> SUSPECTED, with a warning to the owners of the jobs running there.
 * `why` goes in the log and in the event, e.g. "(missed heartbeat)". */
void sched_worker_suspected(worker_t *w, const char *why);
#endif
