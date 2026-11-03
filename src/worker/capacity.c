#include <stdio.h>
#include <unistd.h>
#include "worker.h"

/* 0 ok, -1 if the machine's capacity can't be read or inputs are invalid */
int clamp_capacity(int *cores, long *ram_mb)
{
    if (*cores <= 0 || *ram_mb <= 0) return -1;

    long real_cores = sysconf(_SC_NPROCESSORS_ONLN);
    long pages      = sysconf(_SC_PHYS_PAGES);
    long page_size  = sysconf(_SC_PAGESIZE);
    if (real_cores <= 0 || pages <= 0 || page_size <= 0) return -1;

    long real_ram_mb = (long)(((long long)pages * page_size) / (1024 * 1024));

    if (*cores > real_cores) {
        fprintf(stderr, "[WORKER] WARNING: requested %d cores, machine has %ld. Clamping.\n",
                *cores, real_cores);
        *cores = (int)real_cores;
    }
    if (*ram_mb > real_ram_mb) {
        fprintf(stderr, "[WORKER] WARNING: requested %ld MB RAM, machine has %ld MB. Clamping.\n",
                *ram_mb, real_ram_mb);
        *ram_mb = real_ram_mb;
    }
    /* gpu is just a counter: never clamp */
    return 0;
}