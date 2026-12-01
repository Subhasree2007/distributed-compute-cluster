#define _GNU_SOURCE
#include <fcntl.h>
#include <libgen.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <sys/wait.h>
#include "worker.h"

#define JOB_NPROC_LIMIT 64

/* In the child: print why we failed and exit. 126 = could not set up the job. */
static void child_fail(const char *what)
{
    perror(what);
    _exit(126);
}

/* Returns the child's pid, or -1 if fork failed. Values are host byte order.
 * from_file = 1: the binary is already in the job dir (session.c put it there),
 * run it as ./<basename>. from_file = 0: PATH command, run by name. */
pid_t run_job(uint32_t job_id, const char *path, uint32_t ram_mb, uint32_t time_s,
              int from_file)
{
    pid_t pid = fork();
    if (pid > 0) setpgid(pid, pid);            /* parent too: no race with an early kill(-pid) */
    if (pid != 0) return pid;                  /* parent, or -1 */
    setpgid(0, 0);                             /* own process group: Ctrl+C must not hit jobs */

    char dir[64], logf[96], ckdir[96], envval[100];
    snprintf(dir,   sizeof dir,   "/tmp/osn_job_%u", job_id);
    snprintf(logf,  sizeof logf,  "%s/output.log", dir);
    snprintf(ckdir, sizeof ckdir, "%s/checkpoint", dir);
    snprintf(envval, sizeof envval, "%s/", ckdir);

    int is_root = (geteuid() == 0);
    struct passwd *pw = NULL;
    if (is_root && !(pw = getpwnam("nobody"))) child_fail("getpwnam nobody");

    /* 1. own working directory */
    if (mkdir(dir, 0755) < 0 && access(dir, F_OK) < 0) child_fail("mkdir job dir");
    if (mkdir(ckdir, 0755) < 0 && access(ckdir, F_OK) < 0) child_fail("mkdir checkpoint");

    char *pathcopy = strdup(path);
    if (!pathcopy) child_fail("strdup");

    /* output.log is created before the privilege drop; the open fd stays valid */
    int fd = open(logf, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) child_fail("open output.log");
    dup2(fd, STDOUT_FILENO);
    dup2(fd, STDERR_FILENO);
    close(fd);
    /* the job must never read the worker's terminal (SIGTTIN) or swallow "drain" */
    int nul = open("/dev/null", O_RDONLY);
    if (nul < 0) child_fail("open /dev/null");
    dup2(nul, STDIN_FILENO);
    close(nul);
    if (chdir(dir) < 0) child_fail("chdir");

    if (is_root) {
        if (chown(dir,   pw->pw_uid, pw->pw_gid) < 0) child_fail("chown dir");
        if (chown(ckdir, pw->pw_uid, pw->pw_gid) < 0) child_fail("chown checkpoint");
        /* 2. drop privileges: group first, then user */
        if (setgid(pw->pw_gid) < 0) child_fail("setgid");
        if (setuid(pw->pw_uid) < 0) child_fail("setuid");
    }

    /* 3. CPU time: soft limit = time, hard limit one second later */
    struct rlimit rl = { time_s, time_s + 1 };
    if (setrlimit(RLIMIT_CPU, &rl) < 0) child_fail("RLIMIT_CPU");
    /* 4. memory. The worker itself kills a job whose resident memory goes over
     * ram (tick() in session.c) and reports "Memory limit exceeded".
     * RLIMIT_AS is the OS backstop at twice ram: address space also counts
     * libraries and reserved-but-unused mappings, and at exactly ram a leaking
     * job only sees malloc() fail and is never killed. */
    rl.rlim_cur = rl.rlim_max = (rlim_t)ram_mb * 2 * 1024 * 1024;
    if (setrlimit(RLIMIT_AS, &rl) < 0) child_fail("RLIMIT_AS");
    /* 5. fork-bomb guard (counted per user) */
    rl.rlim_cur = rl.rlim_max = JOB_NPROC_LIMIT;
    if (setrlimit(RLIMIT_NPROC, &rl) < 0) child_fail("RLIMIT_NPROC");

    setenv("OSN_CHECKPOINT_DIR", envval, 1);

    char exe[MAX_PATH_LEN + 4];
    if (from_file) snprintf(exe, sizeof exe, "./%s", basename(pathcopy));
    else           snprintf(exe, sizeof exe, "%s", path);

    char *argv[] = { exe, NULL };
    execvp(exe, argv);
    _exit(errno == ENOENT ? 127 : 126);        /* 127 not found, 126 found but not runnable */
}
/* Non-blocking check whether the job's process has finished.
 * Returns  1: the child was reaped, *wstatus holds its wait status
 *          0: still running
 *         -1: waitpid failed (e.g. ECHILD: no such child); errno is set
 * Does not touch the job: the caller marks it inactive after sending the report. */
int reap_job(const job_t *job, int *wstatus, struct rusage *ru)
{
    for (;;) {
        pid_t r = wait4(job->pid, wstatus, WNOHANG, ru);   /* ru: peak RSS + CPU of the child */
        if (r == job->pid) return 1;
        if (r == 0)        return 0;
        if (errno == EINTR) continue;          /* interrupted by a signal: retry */
        return -1;
    }
}