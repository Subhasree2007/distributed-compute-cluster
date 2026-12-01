/* Worker table (owner: M1) */
#ifndef SCHED_WORKERS_H
#define SCHED_WORKERS_H
#include <stdint.h>
#include <time.h>
#include "jobs.h"
#include "protocol.h"

#define MAX_WORKERS     1024
#define MAX_CACHED      64
#define FIRST_WORKER_ID 1001

typedef struct {
    int      in_use;
    int      id, fd;             /* fd is -1 once the connection is gone */
    worker_state_t state;
    uint32_t total_cores, total_ram, total_gpu;
    uint32_t free_cores,  free_ram,  free_gpu;
    time_t   last_hb;
    long     last_hb_ms;         /* monotonic, drives the heartbeat timeouts */
    int      missed_hb;          /* consecutive missed heartbeats */
    uint32_t cpu_load;           /* 0..100, from heartbeat */
    int      running_jobs;
    char     cached[MAX_CACHED][HASH_LEN];   /* hashes this worker holds */
    int      ncached;
} worker_t;

worker_t   *workers_add(int fd, uint32_t cores, uint32_t ram_mb, uint32_t gpu);
worker_t   *workers_by_id(int id);
worker_t   *workers_slot(int i);         /* NULL if slot i is unused */
void        workers_set_state(worker_t *w, worker_state_t s, const char *why);
const char *worker_state_name(worker_state_t s);

/* Take / give back the resources a job holds on a worker. */
void        workers_reserve(worker_t *w, const job_t *j);
void        workers_release(worker_t *w, const job_t *j);

/* Monotonic clock in milliseconds. */
long        mono_ms(void);
#endif
