/* Worker table (owner: M1) */
#include <string.h>
#include <time.h>
#include "workers.h"
#include "log.h"

static worker_t table[MAX_WORKERS];
static int next_id = FIRST_WORKER_ID;

long mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

const char *worker_state_name(worker_state_t s)
{
    switch (s) {
    case W_ALIVE:     return "ALIVE";
    case W_SUSPECTED: return "SUSPECTED";
    case W_DEAD:      return "DEAD";
    case W_DRAINING:  return "DRAINING";
    }
    return "?";
}

/* Slots are never reused, so a dead worker's id stays valid for job rescue. */
worker_t *workers_add(int fd, uint32_t cores, uint32_t ram_mb, uint32_t gpu)
{
    for (int i = 0; i < MAX_WORKERS; i++) {
        if (table[i].in_use) continue;
        worker_t *w = &table[i];
        memset(w, 0, sizeof *w);
        w->in_use = 1;
        w->id = next_id++;
        w->fd = fd;
        w->state = W_ALIVE;
        w->total_cores = w->free_cores = cores;
        w->total_ram   = w->free_ram   = ram_mb;
        w->total_gpu   = w->free_gpu   = gpu;
        w->last_hb = time(NULL);
        w->last_hb_ms = mono_ms();
        return w;
    }
    return NULL;
}

worker_t *workers_by_id(int id)
{
    for (int i = 0; i < MAX_WORKERS; i++)
        if (table[i].in_use && table[i].id == id) return &table[i];
    return NULL;
}

worker_t *workers_slot(int i)
{
    return (i >= 0 && i < MAX_WORKERS && table[i].in_use) ? &table[i] : NULL;
}

void workers_set_state(worker_t *w, worker_state_t s, const char *why)
{
    if (w->state == s) return;
    log_line("SCHEDULER", "Worker %d -> %s%s%s", w->id, worker_state_name(s),
             why ? " " : "", why ? why : "");
    w->state = s;
}

void workers_reserve(worker_t *w, const job_t *j)
{
    w->free_cores -= j->cores;
    w->free_ram   -= j->ram_mb;
    w->free_gpu   -= j->gpu;
    w->running_jobs++;
}

void workers_release(worker_t *w, const job_t *j)
{
    w->free_cores += j->cores; if (w->free_cores > w->total_cores) w->free_cores = w->total_cores;
    w->free_ram   += j->ram_mb; if (w->free_ram   > w->total_ram)   w->free_ram   = w->total_ram;
    w->free_gpu   += j->gpu;   if (w->free_gpu   > w->total_gpu)   w->free_gpu   = w->total_gpu;
    if (w->running_jobs > 0) w->running_jobs--;
}
