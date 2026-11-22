#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
#include "worker.h"

/* Reads up to cap new bytes after *off. Returns bytes read, 0 = nothing new, -1 = error. */
ssize_t read_new_output(uint32_t job_id, off_t *off, char *buf, size_t cap)
{
    char path[96];
    snprintf(path, sizeof path, "/tmp/osn_job_%u/output.log", job_id);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = pread(fd, buf, cap, *off);
    close(fd);
    if (n > 0) *off += n;
    return n;
}