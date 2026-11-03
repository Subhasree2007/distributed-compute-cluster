#ifndef WORKER_H
#define WORKER_H
#include <sys/types.h>
#include <time.h>
#include "../../common/protocol.h"

typedef enum { KR_NONE, KR_TIMEOUT, KR_CANCEL, KR_PREEMPT, KR_MIGRATE } kill_reason_t;

typedef struct {
    int           active;
    uint32_t      job_id;
    pid_t         pid;
    uint32_t      cores, ram_mb, time_s, gpu;
    time_t        start;            /* for the wall-clock deadline */
    off_t         out_off;          /* how much of output.log is already sent */
    time_t        ckpt_mtime;       /* last seen checkpoint timestamp */
    uint32_t      ckpt_seq;
    uint32_t      peak_ram_mb;
    kill_reason_t killed_reason;
    char          hash[HASH_LEN];
} job_t;

typedef struct {
    char sched_ip[64]; int sched_port; int has_fallback;
    int cores; long ram_mb; int gpu; int discovery_port;
} worker_cfg_t;

int  parse_args(int argc, char **argv, worker_cfg_t *c);   /* from my earlier message */

/* runner.c */
pid_t run_job(const job_t *j);
/* diagnose.c */
job_state_t diagnose(int wstatus, kill_reason_t r, uint32_t time_s, char *out, size_t n);
/* telemetry.c */
int read_job_telemetry(pid_t pid, job_telemetry_t *t);
/* output.c */
ssize_t read_new_output(uint32_t job_id, off_t *off, char *buf, size_t cap);
int clamp_capacity(int *cores, long *ram_mb);
#endif