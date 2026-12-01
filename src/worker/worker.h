#ifndef WORKER_H
#define WORKER_H
#include <sys/resource.h>
#include <sys/types.h>
#include <time.h>
#include "../../common/protocol.h"

typedef enum { KR_NONE, KR_TIMEOUT, KR_CANCEL, KR_PREEMPT, KR_MIGRATE, KR_MEMORY } kill_reason_t;

typedef struct {
    int           active;
    uint32_t      job_id;
    pid_t         pid;
    uint32_t      cores, ram_mb, time_s, gpu;
    long long     start_ms;       /* CLOCK_MONOTONIC, milliseconds */
    off_t         out_off;
    long long     kill_at_ms;     /* migrate: SIGKILL deadline (monotonic ms), 0 = none */
    ino_t         ckpt_ino;       /* last checkpoint seen: inode, mtime and size */
    time_t        ckpt_mtime;
    off_t         ckpt_size;
    uint32_t      ckpt_seq;       /* number of the last checkpoint sent */
    uint32_t      cur_ram_mb;     /* latest sample, sent in heartbeats */
    uint32_t      page_faults;
    uint32_t      peak_ram_mb;
    uint32_t      cpu_ms;
    kill_reason_t killed_reason;
    char          hash[HASH_LEN];
} job_t;

typedef struct {
    char sched_ip[64]; int sched_port; int has_fallback;
    int cores; long ram_mb; int gpu; int discovery_port;
} worker_cfg_t;

/* main.c */
void wlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* cache.c: executable cache (Section 13) */
void cache_init(void);
int  cache_hash_ok(const char *hash);
int  cache_store(const char *src, const char *name, const char *hash);
int  cache_fetch(const char *hash, const char *dst);
int  cache_list(char (*hashes)[HASH_LEN], int max);
int  cache_evict(const char *keep, int (*in_use)(const char *hash));
/* args.c / capacity.c */
int  parse_args(int argc, char **argv, worker_cfg_t *c);
int  clamp_capacity(int *cores, long *ram_mb);
/* session.c: returns 1 if the worker drained and should exit, 0 if the connection was lost */
int  session_run(int fd);
/* runner.c: from_file = 1 runs ./<basename of path> from the job dir, 0 runs path by name */
pid_t run_job(uint32_t job_id, const char *path, uint32_t ram_mb, uint32_t time_s,
              int from_file);
int reap_job(const job_t *job, int *wstatus, struct rusage *ru);
/* diagnose.c */
job_state_t diagnose(int wstatus, kill_reason_t r, uint32_t time_s, uint32_t ram_mb,
                      char *out, size_t n);
/* telemetry.c */
int read_job_telemetry(pid_t pid, job_telemetry_t *t);
/* output.c */
ssize_t read_new_output(uint32_t job_id, off_t *off, char *buf, size_t cap);
/* drain.c */
void drain_init(void);
int  drain_signalled(void);
int  drain_read_stdin(void);
#endif