/* Worker table (owner: M1) */
#ifndef SCHED_WORKERS_H
#define SCHED_WORKERS_H
#include <stdint.h>
#include <time.h>
#include "protocol.h"

#define MAX_WORKERS     256
#define MAX_CACHED      64
#define FIRST_WORKER_ID 1001

typedef struct {
    int      in_use;
    int      id, fd;
    worker_state_t state;
    uint32_t total_cores, total_ram, total_gpu;
    uint32_t free_cores,  free_ram,  free_gpu;
    time_t   last_hb;
    int      missed_hb;          /* consecutive missed heartbeats */
    uint32_t cpu_load;           /* 0..100, from heartbeat */
    int      running_jobs;
    char     cached[MAX_CACHED][HASH_LEN];   /* hashes this worker holds */
    int      ncached;
} worker_t;

worker_t   *workers_add(int fd, uint32_t cores, uint32_t ram_mb, uint32_t gpu);
worker_t   *workers_by_id(int id);
void        workers_set_state(worker_t *w, worker_state_t s, const char *why);
const char *worker_state_name(worker_state_t s);
#endif
