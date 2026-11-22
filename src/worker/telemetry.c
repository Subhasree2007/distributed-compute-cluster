#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "worker.h"

/* Linux only (/proc). TODO: macOS branch with proc_pidinfo() under #ifdef __APPLE__ */
int read_job_telemetry(pid_t pid, job_telemetry_t *t)
{
    char path[64], buf[1024];
    FILE *f;

    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    if (!(f = fopen(path, "r"))) return -1;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;

    char *p = strrchr(buf, ')');               /* the command name can contain spaces */
    if (!p) return -1;
    unsigned long minflt, majflt, ut, st;
    if (sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %lu %*u %lu %*u %lu %lu",
               &minflt, &majflt, &ut, &st) != 4) return -1;
    t->page_faults = (uint32_t)(minflt + majflt);
    t->cpu_time_ms = (uint32_t)((ut + st) * 1000 / sysconf(_SC_CLK_TCK));

    snprintf(path, sizeof path, "/proc/%d/statm", pid);
    if (!(f = fopen(path, "r"))) return -1;
    unsigned long size, rss;
    int ok = (fscanf(f, "%lu %lu", &size, &rss) == 2);
    fclose(f);
    if (!ok) return -1;
    t->cur_ram_mb = (uint32_t)(rss * sysconf(_SC_PAGESIZE) / (1024 * 1024));
    return 0;
}