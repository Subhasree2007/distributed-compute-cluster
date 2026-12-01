#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "worker.h"
#include "../../common/net.h"

#define MAX_JOBS    64
#define TICK_MS     500
#define CHUNK       4096
#define MAX_BINARY  (512u * 1024 * 1024)
#define MIGRATE_GRACE_MS 2000         /* SIGTERM, then SIGKILL this much later */
#define MAX_CACHE_REPORT 1024

static job_t jobs[MAX_JOBS];
static char  rbuf[MAX_MSG_LEN];            /* incoming message buffer */
static int   draining = 0;
static int   g_cores = 1;

static void send_heartbeat(int fd, int cores);

/* monotonic milliseconds: not truncated to whole seconds, not moved by clock changes */
static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
/* the job leads its own process group: signal the whole group so its children die too */
static void kill_job(const job_t *j, int sig)
{
    if (kill(-j->pid, sig) < 0) kill(j->pid, sig);
}

/* refresh a running job's RAM / page faults / CPU and keep its peak RAM */
static void update_telemetry(job_t *j)
{
    job_telemetry_t x = {0};
    if (read_job_telemetry(j->pid, &x) < 0) return;    /* already exited: keep old values */
    j->cur_ram_mb  = x.cur_ram_mb;
    j->page_faults = x.page_faults;
    j->cpu_ms      = x.cpu_time_ms;
    if (x.cur_ram_mb > j->peak_ram_mb) j->peak_ram_mb = x.cur_ram_mb;
}

static job_t *find_job(uint32_t id)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && jobs[i].job_id == id) return &jobs[i];
    return NULL;
}

static int count_active(void)
{
    int n = 0;
    for (int i = 0; i < MAX_JOBS; i++) n += jobs[i].active;
    return n;
}

static int rm_cb(const char *p, const struct stat *s, int t, struct FTW *f)
{ (void)s; (void)t; (void)f; return remove(p); }

static void cleanup_dir(uint32_t id)
{
    char dir[64];
    snprintf(dir, sizeof dir, "/tmp/osn_job_%u", id);
    nftw(dir, rm_cb, 16, FTW_DEPTH | FTW_PHYS);
}

/* send everything new in output.log as MSG_W_PROGRESS chunks */
static void send_output(int fd, job_t *j)
{
    char buf[sizeof(msg_progress_t) + CHUNK];
    ssize_t n;
    while ((n = read_new_output(j->job_id, &j->out_off,
                                buf + sizeof(msg_progress_t), CHUNK)) > 0) {
        msg_progress_t h = { htonl(j->job_id), htonl((uint32_t)n) };
        memcpy(buf, &h, sizeof h);
        if (send_msg(fd, MSG_W_PROGRESS, buf, (uint32_t)(sizeof h + n)) < 0) return;
    }
}
/* ---------- checkpoints (Section 14) ---------- */

static void ckpt_path(uint32_t id, char *buf, size_t n)
{
    snprintf(buf, n, "/tmp/osn_job_%u/checkpoint/state", id);
}

/* Remember the checkpoint that is there before the job starts (a restored one,
 * or none), so the watcher only sends checkpoints the job writes itself. */
static void ckpt_baseline(job_t *j)
{
    char path[96];
    struct stat st;
    ckpt_path(j->job_id, path, sizeof path);
    if (stat(path, &st) == 0) {
        j->ckpt_ino = st.st_ino;  j->ckpt_mtime = st.st_mtime;  j->ckpt_size = st.st_size;
    }
}

/* If the job wrote a new checkpoint/state since we last looked, send it.
 * The job replaces the file with rename(), so every new checkpoint has a new
 * inode, even two within the same second, which mtime alone would miss. */
static void check_checkpoint(int fd, job_t *j)
{
    char path[96];
    ckpt_path(j->job_id, path, sizeof path);
    int in = open(path, O_RDONLY);
    if (in < 0) return;                        /* no checkpoint yet */
    struct stat st;
    if (fstat(in, &st) < 0 || (st.st_ino == j->ckpt_ino && st.st_mtime == j->ckpt_mtime &&
                               st.st_size == j->ckpt_size)) {
        close(in);
        return;                                /* nothing new */
    }
    if (st.st_size > MAX_CKPT_LEN) {
        wlog("Job %u checkpoint is %lld bytes, over the %d byte limit: not sent",
             j->job_id, (long long)st.st_size, MAX_CKPT_LEN);
        j->ckpt_ino = st.st_ino;  j->ckpt_mtime = st.st_mtime;  j->ckpt_size = st.st_size;
        close(in);
        return;
    }

    char buf[sizeof(msg_checkpoint_t) + MAX_CKPT_LEN];
    size_t got = 0;
    ssize_t r;
    while (got < (size_t)st.st_size) {
        r = read(in, buf + sizeof(msg_checkpoint_t) + got, (size_t)st.st_size - got);
        if (r > 0) got += (size_t)r;
        else if (r < 0 && errno == EINTR) continue;    /* interrupted: try again */
        else break;                                    /* error or file shrank */
    }
    close(in);
    if (got != (size_t)st.st_size) return;     /* read failed: try again next tick */

    j->ckpt_ino = st.st_ino;  j->ckpt_mtime = st.st_mtime;  j->ckpt_size = st.st_size;
    msg_checkpoint_t h;
    h.job_id = htonl(j->job_id);
    h.seq    = htonl(++j->ckpt_seq);
    h.len    = htonl((uint32_t)got);
    memcpy(buf, &h, sizeof h);
    send_msg(fd, MSG_W_CHECKPOINT, buf, (uint32_t)(sizeof h + got));
    wlog("Job %u checkpoint #%u sent (%zu bytes)", j->job_id, j->ckpt_seq, got);
}

static void finish_job(int fd, job_t *j, int st, const struct rusage *ru)
{
    /* Leftover background children of the job. Group only: the leader is already
     * reaped, so its pid may belong to someone else now, but a pid is never reused
     * while a process group with that id still has members. */
    kill(-j->pid, SIGKILL);
    send_output(fd, j);                        /* remainder, before the report */
    check_checkpoint(fd, j);                   /* e.g. the last one, written on SIGTERM */

    /* final numbers from wait4(): exact even for jobs shorter than one sample */
#ifdef __APPLE__
    uint32_t peak = (uint32_t)(ru->ru_maxrss / (1024 * 1024));   /* bytes on macOS */
#else
    uint32_t peak = (uint32_t)(ru->ru_maxrss / 1024);            /* KB on Linux */
#endif
    if (peak > j->peak_ram_mb) j->peak_ram_mb = peak;
    uint32_t cpu = (uint32_t)((ru->ru_utime.tv_sec + ru->ru_stime.tv_sec) * 1000 +
                              (ru->ru_utime.tv_usec + ru->ru_stime.tv_usec) / 1000);
    if (cpu > j->cpu_ms) j->cpu_ms = cpu;

    char diag[MAX_DIAG_LEN];
    job_state_t s = diagnose(st, j->killed_reason, j->time_s, j->ram_mb, diag, sizeof diag);

    msg_job_done_t d;
    memset(&d, 0, sizeof d);
    d.job_id      = htonl(j->job_id);
    d.state       = htonl((uint32_t)s);
    d.exit_code   = htonl((uint32_t)(WIFEXITED(st) ? WEXITSTATUS(st)
                                     : WIFSIGNALED(st) ? -WTERMSIG(st) : 0));
    d.peak_ram_mb = htonl(j->peak_ram_mb);
    d.cpu_time_ms = htonl(j->cpu_ms);
    snprintf(d.diagnosis, sizeof d.diagnosis, "%s", diag);
    send_msg(fd, MSG_W_JOB_DONE, &d, sizeof d);

    wlog("Job %u finished: %s", j->job_id, diag);
    cleanup_dir(j->job_id);                    /* only after the final report */
    j->active = 0;
}

/* ---------- receiving what ASSIGN_JOB promised ---------- */

/* Keep the scheduler happy while a long transfer blocks the main loop. */
static void keepalive(int fd)
{
    static time_t last;
    if (time(NULL) - last >= HEARTBEAT_SEC) {
        send_heartbeat(fd, g_cores);
        last = time(NULL);
    }
}

static int write_file(int fd, const char *p, size_t n)
{
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        p += w; n -= (size_t)w;
    }
    return 0;
}

/* JOB_DONE for a job that never started. state JOB_FAILED = the job itself is bad,
 * JOB_QUEUED = not the job's fault (draining, table full): requeue, no attempt used. */
static void report_done(int fd, uint32_t id, job_state_t state, const char *why)
{
    msg_job_done_t d;
    memset(&d, 0, sizeof d);
    d.job_id = htonl(id);
    d.state  = htonl((uint32_t)state);
    snprintf(d.diagnosis, sizeof d.diagnosis, "%s", why);
    send_msg(fd, MSG_W_JOB_DONE, &d, sizeof d);
    if (state == JOB_QUEUED) wlog("Job %u rejected, handed back to scheduler: %s", id, why);
    else                     wlog("Job %u failed before start: %s", id, why);
}

/* Receive the MSG_S_CHECKPOINT that ASSIGN_JOB promised and store it as
 * <dir>/checkpoint/state. Returns 0 ok, 1 local write failure (stream still in
 * sync), -1 protocol error or connection lost. */
static int recv_checkpoint(int fd, uint32_t id, const char *dir, uint32_t *seq)
{
    uint32_t type, len;
    if (recv_msg(fd, &type, rbuf, sizeof rbuf, &len) < 0) return -1;
    if (type != MSG_S_CHECKPOINT || len < sizeof(msg_checkpoint_t)) return -1;
    msg_checkpoint_t h;
    memcpy(&h, rbuf, sizeof h);
    uint32_t n = ntohl(h.len);
    if (ntohl(h.job_id) != id || n != len - sizeof h || n > MAX_CKPT_LEN) return -1;
    *seq = ntohl(h.seq);                       /* new checkpoints continue from this number */

    char ck[96], tmp[112], st[112];
    snprintf(ck,  sizeof ck,  "%s/checkpoint", dir);
    snprintf(tmp, sizeof tmp, "%s/state.tmp", ck);
    snprintf(st,  sizeof st,  "%s/state", ck);
    mkdir(ck, 0755);
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) return 1;
    int bad = write_file(out, rbuf + sizeof h, n) < 0;
    bad |= close(out) < 0;
    if (!bad && rename(tmp, st) < 0) bad = 1;
    return bad;
}

/* Receive `size` bytes of MSG_S_BINARY_DATA chunks into `file`.
 * Returns 0 ok, 1 local write failure (stream still in sync), -1 protocol/connection error. */
static int recv_binary(int fd, uint32_t id, const char *file, uint32_t size)
{
    int out = open(file, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    int bad = (out < 0);
    if (out >= 0) fchmod(out, 0755);
    uint32_t got = 0;

    while (got < size) {
        uint32_t type, len;
        if (recv_msg(fd, &type, rbuf, sizeof rbuf, &len) < 0 ||
            type != MSG_S_BINARY_DATA || len < sizeof(msg_binary_chunk_t)) {
            if (out >= 0) close(out);
            return -1;
        }
        msg_binary_chunk_t h;
        memcpy(&h, rbuf, sizeof h);
        uint32_t n = ntohl(h.len);
        if (ntohl(h.job_id) != id || n == 0 || n != len - sizeof h || n > size - got) {
            if (out >= 0) close(out);
            return -1;
        }
        if (!bad && write_file(out, rbuf + sizeof h, n) < 0) bad = 1;
        got += n;
        keepalive(fd);
    }
    if (out >= 0 && close(out) < 0) bad = 1;
    return bad;
}

/* ---------- executable cache (Section 13) ---------- */

/* Tell the scheduler every program hash in the cache folder. */
static void send_cache_report(int fd)
{
    static char buf[sizeof(msg_cache_report_t) + MAX_CACHE_REPORT * HASH_LEN];
    char (*hashes)[HASH_LEN] = (char (*)[HASH_LEN])(buf + sizeof(msg_cache_report_t));
    int n = cache_list(hashes, MAX_CACHE_REPORT);
    msg_cache_report_t r = { htonl((uint32_t)n) };
    memcpy(buf, &r, sizeof r);
    send_msg(fd, MSG_W_CACHE_REPORT, buf, (uint32_t)(sizeof r + (size_t)n * HASH_LEN));
    wlog("Cache report sent: %d program(s)", n);
}
/* Is a running job using this cached program? Those are never evicted. */
static int hash_in_use(const char *hash)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && strcmp(jobs[i].hash, hash) == 0) return 1;
    return 0;
}
/* Mode 1: keep a copy of the program that just arrived, then make room. */
static void cache_keep(int fd, job_t *j, const char *file, const char *name, const char *hash)
{
    if (!cache_hash_ok(hash)) return;          /* no hash: the scheduler is not caching it */
    if (cache_store(file, name, hash) < 0) {
        wlog("Job %u: could not store %s in the cache", j->job_id, name);
        return;
    }
    snprintf(j->hash, sizeof j->hash, "%s", hash);
    wlog("Job %u: stored %s in cache (%.8s...)", j->job_id, name, hash);
    if (cache_evict(hash, hash_in_use) > 0)
        send_cache_report(fd);                 /* so the scheduler forgets what is gone */
}

/* returns 0 normally, -1 if the connection is unusable */
static int handle_assign(int fd, const char *p, uint32_t len)
{
    if (len != sizeof(msg_assign_job_t)) {
        wlog("Bad ASSIGN_JOB length %u", len);  /* no job id to answer: protocol error */
        return -1;
    }
    msg_assign_job_t a;
    memcpy(&a, p, sizeof a);                   /* rbuf is reused for the data below */
    uint32_t id = ntohl(a.job_id);

    /* Never drop an assignment silently: the scheduler would think it is RUNNING forever.
     * Any checkpoint/binary messages that follow are skipped by the main loop. */
    if (draining)     { report_done(fd, id, JOB_QUEUED, "Worker is draining"); return 0; }
    if (find_job(id)) { wlog("Job %u is already running here, ignoring duplicate", id); return 0; }
    job_t *j = NULL;
    for (int i = 0; i < MAX_JOBS && !j; i++) if (!jobs[i].active) j = &jobs[i];
    if (!j)           { report_done(fd, id, JOB_QUEUED, "Worker job table full"); return 0; }

    /* job ids restart at 1 when the scheduler restarts: never reuse an old dir's
     * output.log or checkpoint/state */
    cleanup_dir(id);

    memset(j, 0, sizeof *j);
    j->job_id = id;  j->cores = ntohl(a.cores);  j->ram_mb = ntohl(a.ram_mb);
    j->time_s = ntohl(a.time_s);  j->gpu = ntohl(a.gpu);
    a.path[MAX_PATH_LEN - 1] = '\0';
    a.hash[HASH_LEN - 1] = '\0';
    uint32_t mode = ntohl(a.transfer_mode), fsize = ntohl(a.file_size);
    char dir[64];
    snprintf(dir, sizeof dir, "/tmp/osn_job_%u", id);
    const char *why = NULL;

    if (mode > 2) why = "Unknown transfer mode";
    if (mode == 1 && fsize > MAX_BINARY) return -1;   /* absurd size: drop the connection */

    if (mode != 0 || ntohl(a.has_checkpoint))
        mkdir(dir, 0755);

    /* order fixed by the protocol: checkpoint first, then binary */
    if (ntohl(a.has_checkpoint)) {
        int r = recv_checkpoint(fd, id, dir, &j->ckpt_seq);
        if (r < 0) { cleanup_dir(id); return -1; }
        if (r > 0 && !why) why = "Could not store checkpoint";
    }
    if (mode == 1 || mode == 2) {
        const char *slash = strrchr(a.path, '/');
        const char *base = slash ? slash + 1 : a.path;
        if (*base == '\0' || !strcmp(base, ".") || !strcmp(base, "..")) {
            if (!why) why = "Bad binary name";
            base = "bad_name";
        }
        char file[sizeof dir + MAX_PATH_LEN + 2];
        snprintf(file, sizeof file, "%s/%s", dir, base);
        if (mode == 1) {
            int r = recv_binary(fd, id, file, fsize);
            if (r < 0) { cleanup_dir(id); return -1; }
            if (r > 0 && !why) why = "Could not store binary";
            if (!why) cache_keep(fd, j, file, base, a.hash);
        } else if (!why) {                             /* mode 2: "you already have it" */
            if (!cache_hash_ok(a.hash) || cache_fetch(a.hash, file) < 0) {
                /* the file is gone: CACHE_MISS first, then hand the job back as
                 * QUEUED so it is resent in full without using an attempt */
                msg_cache_miss_t m;
                memset(&m, 0, sizeof m);
                m.job_id = htonl(id);
                snprintf(m.hash, sizeof m.hash, "%s", a.hash);
                send_msg(fd, MSG_W_CACHE_MISS, &m, sizeof m);
                wlog("Job %u: cached %s (%.8s...) is missing, asking for the full file", id, base, a.hash);
                report_done(fd, id, JOB_QUEUED, "Cached binary missing");
                cleanup_dir(id);
                return 0;
            }
            snprintf(j->hash, sizeof j->hash, "%s", a.hash);
            wlog("Job %u: running cached %s (%.8s...), nothing transferred", id, base, a.hash);
        }
        memmove(a.path, base, strlen(base) + 1);       /* base points into a.path */
    }

    if (why) { report_done(fd, id, JOB_FAILED, why); cleanup_dir(id); return 0; }

    ckpt_baseline(j);                          /* before fork: the job may write at once */
    if (ntohl(a.has_checkpoint))
        wlog("Job %u ASSIGNED, resuming from checkpoint #%u, forking...", id, j->ckpt_seq);
    else
        wlog("Job %u ASSIGNED, forking...", id);
    pid_t pid = run_job(id, a.path, j->ram_mb, j->time_s, mode != 0);
    if (pid < 0) { report_done(fd, id, JOB_FAILED, "fork failed"); cleanup_dir(id); return 0; }
    j->pid = pid;  j->start_ms = now_ms();  j->active = 1;
    return 0;
}

/* CANCEL and PREEMPT: SIGKILL the job now. tick() reaps it and finish_job()
 * reports CANCELLED (cancel) or QUEUED (preempt, no attempt used); see diagnose(). */
static void handle_stop(const char *p, uint32_t len, kill_reason_t why)
{
    if (len != sizeof(msg_cancel_job_t)) return;
    msg_cancel_job_t c;
    memcpy(&c, p, sizeof c);
    job_t *j = find_job(ntohl(c.job_id));
    if (!j) return;
    /* first reason wins, except that a pending migration can still be overridden */
    if (j->killed_reason != KR_NONE && j->killed_reason != KR_MIGRATE) return;
    j->killed_reason = why;
    j->kill_at_ms = 0;                         /* SIGKILL now replaces a migration's grace period */
    wlog("Job %u: %s, killing", j->job_id, why == KR_PREEMPT ? "preempted" : "cancel requested");
    kill_job(j, SIGKILL);                      /* reaped by tick() */
}

/* MIGRATE: SIGTERM now so the job can write one last checkpoint; tick() sends
 * SIGKILL after MIGRATE_GRACE_MS if it is still running. Reported as QUEUED. */
static void handle_migrate(const char *p, uint32_t len)
{
    if (len != sizeof(msg_cancel_job_t)) return;
    msg_cancel_job_t c;
    memcpy(&c, p, sizeof c);
    job_t *j = find_job(ntohl(c.job_id));
    if (!j || j->killed_reason != KR_NONE) return;
    j->killed_reason = KR_MIGRATE;
    j->kill_at_ms = now_ms() + MIGRATE_GRACE_MS;
    wlog("Job %u: migration requested, sending SIGTERM", j->job_id);
    kill_job(j, SIGTERM);
}

static void send_heartbeat(int fd, int cores)
{
    char buf[sizeof(msg_heartbeat_t) + MAX_JOBS * sizeof(job_telemetry_t)];
    msg_heartbeat_t hb;
    job_telemetry_t *t = (job_telemetry_t *)(buf + sizeof hb);
    uint32_t n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].active) continue;
        job_telemetry_t x;                     /* sampled in tick(), just packed here */
        x.job_id      = htonl(jobs[i].job_id);
        x.cur_ram_mb  = htonl(jobs[i].cur_ram_mb);
        x.page_faults = htonl(jobs[i].page_faults);
        x.cpu_time_ms = htonl(jobs[i].cpu_ms);
        t[n++] = x;
    }

    double la[1] = {0};
    getloadavg(la, 1);
    long load = (long)(la[0] / cores * 100);
    if (load > 100) load = 100;
    if (load < 0) load = 0;

    hb.cpu_load_pct = htonl((uint32_t)load);
    hb.running_jobs = htonl(n);
    memcpy(buf, &hb, sizeof hb);
    send_msg(fd, MSG_W_HEARTBEAT, buf, (uint32_t)(sizeof hb + n * sizeof *t));
}

/* every ~500 ms: stream output, enforce wall-clock limit, reap finished jobs */
static void tick(int fd)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        job_t *j = &jobs[i];
        if (!j->active) continue;

        send_output(fd, j);
        check_checkpoint(fd, j);
        update_telemetry(j);
        if (j->killed_reason == KR_NONE && j->cur_ram_mb > j->ram_mb) {
            wlog("Job %u uses %u MB, over its %u MB limit: killing", j->job_id,
                 j->cur_ram_mb, j->ram_mb);
            j->killed_reason = KR_MEMORY;
            kill_job(j, SIGKILL);
        }
        if (j->kill_at_ms && now_ms() >= j->kill_at_ms) {
            wlog("Job %u still running after SIGTERM, sending SIGKILL", j->job_id);
            kill_job(j, SIGKILL);
            j->kill_at_ms = 0;
        }
        if (j->killed_reason == KR_NONE &&
            now_ms() - j->start_ms >= (long long)j->time_s * 1000) {
            j->killed_reason = KR_TIMEOUT;
            kill_job(j, SIGKILL);
        }
        int st = 0;
        struct rusage ru;
        memset(&ru, 0, sizeof ru);
        int r = reap_job(j, &st, &ru);
        if (r == 1) {
            finish_job(fd, j, st, &ru);
        } else if (r < 0) {
            /* child vanished: report it instead of leaving the job stuck */
            report_done(fd, j->job_id, JOB_FAILED, "Lost track of job process");
            cleanup_dir(j->job_id);
            j->active = 0;
        }
    }
}

static void kill_all_jobs(void)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].active) continue;
        kill_job(&jobs[i], SIGKILL);
        waitpid(jobs[i].pid, NULL, 0);
        cleanup_dir(jobs[i].job_id);
        jobs[i].active = 0;
    }
}

static void start_drain(int fd)
{
    if (draining) return;
    draining = 1;
    wlog("Worker ALIVE -> DRAINING");
    wlog("Draining initiated locally.");
    send_msg(fd, MSG_W_DRAINING, NULL, 0);
}

/* Returns 1 if drained and the worker should exit, 0 if the connection was lost. */
int session_run(int fd)
{
    wlog("Heartbeat active. Waiting for jobs...");
    send_cache_report(fd);                     /* what survived a restart */
    draining = 0;
    /* getloadavg() is machine-wide, so divide by the machine's real cores,
     * not the (possibly smaller) number this worker advertises */
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    g_cores = ncpu > 0 ? (int)ncpu : 1;
    drain_init();
    struct pollfd p[2] = { { fd, POLLIN, 0 }, { STDIN_FILENO, POLLIN, 0 } };
    time_t last_hb = 0;

    for (;;) {
        int r = poll(p, 2, TICK_MS);
        if (r < 0 && errno != EINTR) break;

        if (r > 0 && (p[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            uint32_t type, len;
            if (recv_msg(fd, &type, rbuf, sizeof rbuf, &len) < 0) break;
            switch (type) {
            case MSG_S_ASSIGN_JOB:
                if (handle_assign(fd, rbuf, len) < 0) goto lost;
                break;
            case MSG_S_CANCEL_JOB:  handle_stop(rbuf, len, KR_CANCEL);  break;
            case MSG_S_PREEMPT_JOB: handle_stop(rbuf, len, KR_PREEMPT); break;
            case MSG_S_CHECKPOINT:                 /* data for an assignment we rejected */
            case MSG_S_BINARY_DATA: break;
            case MSG_S_MIGRATE_JOB: handle_migrate(rbuf, len); break;
            default: wlog("Ignoring message type %u", type);
            }
        }
        if (r > 0 && (p[1].revents & (POLLIN | POLLHUP))) {
            int d = drain_read_stdin();
            if (d < 0) p[1].fd = -1;           /* stdin closed: stop polling it */
            else if (d == 1) start_drain(fd);
        }
        if (drain_signalled()) start_drain(fd);

        tick(fd);
        if (time(NULL) - last_hb >= HEARTBEAT_SEC) {
            send_heartbeat(fd, g_cores);
            last_hb = time(NULL);
        }
        if (draining && count_active() == 0) {
            wlog("Drain complete (0 active jobs). Exiting gracefully.");
            return 1;
        }
    }
lost:
    kill_all_jobs();                           /* connection lost: kill jobs */
    return draining;                           /* if draining, exit instead of re-registering */
}