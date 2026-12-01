/* Recurring (cron) jobs (Section 12). Owner: M3 */
#include "cron.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <string.h>
#include "events.h"
#include "jobs.h"
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "workers.h"                 
#if defined(__has_include)
#  if __has_include("transfer.h")
#    include "transfer.h"            /* hashing of the binary (Section 13) */
#    define HAVE_TRANSFER 1
#  endif
#endif

typedef struct {
    uint32_t id;                    
    int      active;                 
    char     user[MAX_USERNAME];
    char     path[MAX_PATH_LEN];
    uint32_t cores, ram_mb, gpu, time_s, prio, group_id, every_s;
    int      preemptible;
    uint32_t runs;                   /* copies injected so far */
    long     next_due;              
} cron_t;

static cron_t crons[MAX_CRONS];
static int    ncrons;

uint32_t cron_register(const char *user, const char *path, uint32_t cores, uint32_t ram_mb,
                       uint32_t gpu, uint32_t time_s, uint32_t prio, int preemptible,
                       uint32_t group_id, uint32_t every_s)
{
    if (ncrons == MAX_CRONS || every_s == 0)
        return 0;
    cron_t *c = &crons[ncrons];
    memset(c, 0, sizeof *c);
    c->id = (uint32_t)ncrons + 1;
    c->active = 1;
    snprintf(c->user, sizeof c->user, "%s", user);
    snprintf(c->path, sizeof c->path, "%s", path);
    c->cores = cores; c->ram_mb = ram_mb; c->gpu = gpu; c->time_s = time_s; c->prio = prio;
    c->group_id = group_id; c->every_s = every_s; c->preemptible = preemptible;
    c->next_due = mono_ms();                         /* first copy goes in immediately */
    ncrons++;
    log_line("SCHEDULER", "Cron %u registered by %s: every %us: %s", c->id, user, every_s, path);
    return c->id;
}

static void inject(cron_t *c)
{
    if (jobs_queued_count() >= QUEUE_CAP) {
        log_line("SCHEDULER", "Cron %u skipped a run for %s: queue full", c->id, c->user);
        return;
    }
    job_t *j = jobs_create(c->user, c->path, c->cores, c->ram_mb, c->gpu, c->time_s, c->prio);
    if (!j) {
        log_line("SCHEDULER", "Cron %u skipped a run for %s: job table full", c->id, c->user);
        return;
    }
    j->preemptible = c->preemptible;
    j->group_id = c->group_id;
#ifdef HAVE_TRANSFER
    transfer_prepare_job(j);
#endif
    c->runs++;
    log_line("SCHEDULER", "Cron %u injected Job %u (run #%u) for %s", c->id, j->id, c->runs, c->user);
    events_to_owner(j, "Cron %u injected Job %u (run #%u).", c->id, j->id, c->runs);
}

void cron_tick(void)
{
    long now = mono_ms();
    for (int i = 0; i < ncrons; i++) {
        cron_t *c = &crons[i];
        if (!c->active || now < c->next_due)
            continue;
        inject(c);                                   
        c->next_due += (long)c->every_s * 1000L;
        if (c->next_due <= now)                      
            c->next_due = now + (long)c->every_s * 1000L;
    }
}

int cron_cancel(uint32_t id, const char *requested_by, char *text, size_t text_len)
{
    if (id == 0 || id > (uint32_t)ncrons) {
        snprintf(text, text_len, "No such cron template: %u", id);
        return 0;
    }
    cron_t *c = &crons[id - 1];
    if (!c->active) {
        snprintf(text, text_len, "Cron template %u is already cancelled.", id);
        return 0;
    }
    c->active = 0;
    log_line("SCHEDULER", "Cron %u cancelled by %s (%u runs so far)", id, requested_by, c->runs);
    snprintf(text, text_len, "Cron template %u cancelled; no more copies will be created.", id);
    return 1;
}

int cron_send_list(int fd)
{
    static uint8_t out[sizeof(msg_crons_t) + MAX_CRONS * sizeof(msg_cron_t)] __attribute__((aligned(8)));
    msg_cron_t *e = (msg_cron_t *)(out + sizeof(msg_crons_t));
    uint32_t n = 0;
    for (int i = 0; i < ncrons; i++) {
        const cron_t *c = &crons[i];
        if (!c->active)
            continue;
        memset(&e[n], 0, sizeof e[n]);
        e[n].template_id = htonl(c->id);
        e[n].every_s = htonl(c->every_s);
        e[n].runs = htonl(c->runs);
        snprintf(e[n].user, sizeof e[n].user, "%s", c->user);
        snprintf(e[n].path, sizeof e[n].path, "%s", c->path);
        n++;
    }
    msg_crons_t h = { htonl(n) };
    memcpy(out, &h, sizeof h);
    return send_msg(fd, MSG_S_CRONS, out, (uint32_t)(sizeof h + n * sizeof(msg_cron_t))) < 0 ? -1 : 0;
}
