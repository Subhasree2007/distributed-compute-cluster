#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include "worker.h"

static const char *sig_desc(int s)
{
    switch (s) {
    case SIGSEGV: return "SIGSEGV - Segmentation Fault";
    case SIGFPE:  return "SIGFPE - Floating Point Exception";
    case SIGABRT: return "SIGABRT - Aborted";
    case SIGBUS:  return "SIGBUS - Bus Error";
    case SIGILL:  return "SIGILL - Illegal Instruction";
    case SIGKILL: return "SIGKILL - Killed";
    case SIGTERM: return "SIGTERM - Terminated";
    case SIGXCPU: return "SIGXCPU - CPU Time Limit Exceeded";
    default:      return "Unknown signal";
    }
}

job_state_t diagnose(int st, kill_reason_t r, uint32_t time_s, uint32_t ram_mb,
                      char *out, size_t n)
{
    switch (r) {                               /* we killed it: report our reason */
    case KR_TIMEOUT: snprintf(out, n, "Wall-clock timeout exceeded (%us limit)", time_s);
                     return JOB_FAILED;
    case KR_CANCEL:  snprintf(out, n, "Cancelled");  return JOB_CANCELLED;
    case KR_PREEMPT: snprintf(out, n, "Preempted");  return JOB_QUEUED;
    case KR_MIGRATE: snprintf(out, n, "Migrated");   return JOB_QUEUED;
    case KR_MEMORY:  snprintf(out, n, "Memory limit exceeded (%uMB limit)", ram_mb);
                    return JOB_FAILED;
    default: break;
    }
    if (WIFEXITED(st)) {
        int c = WEXITSTATUS(st);
        if (c == 0) { snprintf(out, n, "Exited normally"); return JOB_COMPLETED; }
        if (c == 127)      snprintf(out, n, "Exited with code 127 (command not found)");
        else if (c == 126) snprintf(out, n, "Exited with code 126 (cannot execute: permission denied or job setup failed)");
        else      snprintf(out, n, "Exited with code %d", c);
        return JOB_FAILED;
    }
    if (WIFSIGNALED(st)) {
        int s = WTERMSIG(st);
        if (s == SIGXCPU) {                    /* CPU limit hit: same as wall-clock timeout */
            snprintf(out, n, "Wall-clock timeout exceeded (%us limit)", time_s);
            return JOB_FAILED;
        }
        snprintf(out, n, "Terminated by signal %d (%s)", s, sig_desc(s));
        return JOB_FAILED;
    }
    snprintf(out, n, "Unknown termination");
    return JOB_FAILED;
}