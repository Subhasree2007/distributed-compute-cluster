/* Worker table (owner: M1) */
#include <string.h>
#include "workers.h"
#include "log.h"

static worker_t table[MAX_WORKERS];
static int next_id = FIRST_WORKER_ID;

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

void workers_set_state(worker_t *w, worker_state_t s, const char *why)
{
    if (w->state == s) return;
    log_line("SCHEDULER", "Worker %d %s -> %s%s%s", w->id,
             worker_state_name(w->state), worker_state_name(s),
             why ? " " : "", why ? why : "");
    w->state = s;
}
