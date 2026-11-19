#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ftw.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <errno.h>
#include "worker.h"
#include "../../common/net.h"

#define MAX_JOBS   64
#define TICK_MS    500
#define CHUNK      4096

static job_t jobs[MAX_JOBS];
static char  rbuf[MAX_MSG_LEN];            /* incoming message buffer */

static int draining = 0;

static job_t *find_job(uint32_t id)
{
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].active && jobs[i].job_id == id) return &jobs[i];
    return NULL;
}

static int __attribute__((unused)) count_active(void){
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

static void finish_job(int fd, job_t *j, int st)
{
    send_output(fd, j);                        /* remainder, before the report */

    char diag[MAX_DIAG_LEN];
    job_state_t s = diagnose(st, j->killed_reason, j->time_s, diag, sizeof diag);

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

static void handle_assign(int fd, const char *p, uint32_t len)
{
    if (draining) { wlog("Draining: ignoring new job assignment"); return; }
    if (len != sizeof(msg_assign_job_t)) { wlog("Bad ASSIGN_JOB length %u", len); return; }
    msg_assign_job_t a;
    memcpy(&a, p, sizeof a);
    uint32_t id = ntohl(a.job_id);

    job_t *j = NULL;
    for (int i = 0; i < MAX_JOBS && !j; i++) if (!jobs[i].active) j = &jobs[i];
    if (!j) { wlog("Job table full, ignoring job %u", id); return; }

    memset(j, 0, sizeof *j);
    j->job_id = id;  j->cores = ntohl(a.cores);  j->ram_mb = ntohl(a.ram_mb);
    j->time_s = ntohl(a.time_s);  j->gpu = ntohl(a.gpu);
    a.path[MAX_PATH_LEN - 1] = '\0';

    /* TODO (Week 4/5): transfer_mode 1 (receive BINARY_DATA chunks), mode 2 (cache),
       and has_checkpoint (receive MSG_S_CHECKPOINT first). Do not start the job
       until everything the flags promise has arrived. */
    if (ntohl(a.transfer_mode) != 0 || ntohl(a.has_checkpoint) != 0) {
        wlog("Job %u: transfer/checkpoint not supported yet", id);
        return;
    }

    wlog("Job %u ASSIGNED, forking...", id);
    pid_t pid = run_job(id, a.path, j->ram_mb, j->time_s);
    if (pid < 0) { wlog("fork failed for job %u", id); return; }
    j->pid = pid;  j->start = time(NULL);  j->active = 1;
    (void)fd;
}

static void handle_cancel(const char *p, uint32_t len)
{
    if (len != sizeof(msg_cancel_job_t)) return;
    msg_cancel_job_t c;
    memcpy(&c, p, sizeof c);
    job_t *j = find_job(ntohl(c.job_id));
    if (!j) return;
    j->killed_reason = KR_CANCEL;
    kill(j->pid, SIGKILL);                     /* reaped by tick() */
}

static void send_heartbeat(int fd, int cores)
{
    char buf[sizeof(msg_heartbeat_t) + MAX_JOBS * sizeof(job_telemetry_t)];
    msg_heartbeat_t hb;
    job_telemetry_t *t = (job_telemetry_t *)(buf + sizeof hb);
    uint32_t n = 0;

    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].active) continue;
        job_telemetry_t x = {0};
        if (read_job_telemetry(jobs[i].pid, &x) == 0) {
            if (x.cur_ram_mb > jobs[i].peak_ram_mb) jobs[i].peak_ram_mb = x.cur_ram_mb;
            jobs[i].cpu_ms = x.cpu_time_ms;
        } else {
            x.cur_ram_mb = jobs[i].peak_ram_mb;  x.cpu_time_ms = jobs[i].cpu_ms;
        }
        x.job_id      = htonl(jobs[i].job_id);
        x.cur_ram_mb  = htonl(x.cur_ram_mb);
        x.page_faults = htonl(x.page_faults);
        x.cpu_time_ms = htonl(x.cpu_time_ms);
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

        if (j->killed_reason == KR_NONE &&
            difftime(time(NULL), j->start) >= j->time_s) {
            j->killed_reason = KR_TIMEOUT;
            kill(j->pid, SIGKILL);
        }
        int st;
        if (waitpid(j->pid, &st, WNOHANG) == j->pid) finish_job(fd, j, st);
    }
}

static void kill_all_jobs(void)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].active) continue;
        kill(jobs[i].pid, SIGKILL);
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
int session_run(int fd, int cores)
{
    wlog("Heartbeat active. Waiting for jobs...");
    draining = 0;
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
            case MSG_S_ASSIGN_JOB: handle_assign(fd, rbuf, len); break;
            case MSG_S_CANCEL_JOB: handle_cancel(rbuf, len);     break;
            /* TODO: PREEMPT (Week 4), MIGRATE (Week 5) */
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
            send_heartbeat(fd, cores);
            last_hb = time(NULL);
        }
        if (draining && count_active() == 0) {
            wlog("Drain complete (0 active jobs). Exiting gracefully.");
            return 1;
        }
    }
    kill_all_jobs();                           /* connection lost: kill jobs */
    return draining;                           /* if draining, exit instead of re-registering */
}