/* Binary send and per-worker cache-hash tracking (Section 13). Owner: M3 */
#include "transfer.h"
#include "checkpoint.h"
#include <arpa/inet.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "log.h"
#include "net.h"
#include "protocol.h"
#include "sha.h"

#define CHUNK 32768              

static long file_size_of(const char *path)
{
    struct stat st;
    if (strchr(path, '/') == NULL)
        return -1;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode) || access(path, R_OK) < 0)
        return -1;
    if ((unsigned long long)st.st_size > 0xFFFFFFFFull)
        return -1;                       
    return (long)st.st_size;
}

void transfer_prepare_job(job_t *j)
{
    j->hash[0] = '\0';
    if (file_size_of(j->path) < 0)
        return;
    if (hash_file_hex(j->path, j->hash) < 0)
        j->hash[0] = '\0';
}

/* ---------- the set of hashes a worker holds ---------- */

int worker_has_hash(const worker_t *w, const char *hash)
{
    if (hash[0] == '\0')
        return 0;
    for (int i = 0; i < w->ncached; i++)
        if (strcmp(w->cached[i], hash) == 0)
            return 1;
    return 0;
}

static void cache_add(worker_t *w, const char *hash)
{
    if (worker_has_hash(w, hash))
        return;
    if (w->ncached == MAX_CACHED) {                 
        memmove(w->cached[0], w->cached[1], (size_t)(MAX_CACHED - 1) * HASH_LEN);
        w->ncached--;
    }
    snprintf(w->cached[w->ncached++], HASH_LEN, "%s", hash);
}

static void cache_forget(worker_t *w, const char *hash)
{
    for (int i = 0; i < w->ncached; i++) {
        if (strcmp(w->cached[i], hash) == 0) {
            memmove(w->cached[i], w->cached[i + 1], (size_t)(w->ncached - i - 1) * HASH_LEN);
            w->ncached--;
            return;
        }
    }
}

void transfer_worker_reset(worker_t *w)
{
    w->ncached = 0;
}

int transfer_on_cache_report(worker_t *w, const void *buf, uint32_t len)
{
    msg_cache_report_t h;
    if (len < sizeof h)
        return -1;
    memcpy(&h, buf, sizeof h);
    uint32_t count = ntohl(h.count);
    if (count > (len - sizeof h) / HASH_LEN || len != sizeof h + (size_t)count * HASH_LEN) {
        log_line("SCHEDULER", "Worker %d sent a malformed cache report", w->id);
        return -1;
    }
    w->ncached = 0;
    const char *p = (const char *)buf + sizeof h;
    for (uint32_t i = 0; i < count && w->ncached < MAX_CACHED; i++) {
        char hash[HASH_LEN];
        memcpy(hash, p + (size_t)i * HASH_LEN, HASH_LEN);
        hash[HASH_LEN - 1] = '\0';
        if (hash[0])
            cache_add(w, hash);
    }
    log_line("SCHEDULER", "Worker %d cache report: %d program(s)", w->id, w->ncached);
    return 0;
}

int transfer_on_cache_miss(worker_t *w, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_cache_miss_t))
        return -1;
    msg_cache_miss_t m;
    memcpy(&m, buf, sizeof m);
    m.hash[HASH_LEN - 1] = '\0';
    cache_forget(w, m.hash);
    log_line("SCHEDULER", "Worker %d no longer has %.8s... (Job %u), will send the full file",
             w->id, m.hash, ntohl(m.job_id));
    return 0;
}

/* ---------- sending a job ---------- */

/* Stream the file as MSG_S_BINARY_DATA. 0 ok, -1 on a read or send error. */
static int send_file(int fd, uint32_t job_id, const char *path, uint32_t total)
{
    int in = open(path, O_RDONLY);
    if (in < 0)
        return -1;
    static char buf[sizeof(msg_binary_chunk_t) + CHUNK];
    uint32_t sent = 0;
    int rc = 0;
    while (sent < total) {
        uint32_t want = total - sent > CHUNK ? CHUNK : total - sent;
        ssize_t n = read(in, buf + sizeof(msg_binary_chunk_t), want);
        if (n <= 0) { rc = -1; break; }             
        msg_binary_chunk_t h = { htonl(job_id), htonl((uint32_t)n) };
        memcpy(buf, &h, sizeof h);
        if (send_msg(fd, MSG_S_BINARY_DATA, buf, (uint32_t)(sizeof h + (size_t)n)) < 0) { rc = -1; break; }
        sent += (uint32_t)n;
    }
    close(in);
    return rc;
}

int transfer_send_job(worker_t *w, job_t *j)
{
    uint32_t mode = 0, size = 0;

    long fsz = j->hash[0] ? file_size_of(j->path) : -1;
    if (fsz >= 0) {
        mode = worker_has_hash(w, j->hash) ? 2 : 1;
        size = (uint32_t)fsz;
        if (mode == 1) {                
            char now[HASH_LEN];
            if (hash_file_hex(j->path, now) == 0 && strcmp(now, j->hash) != 0) {
                snprintf(j->hash, sizeof j->hash, "%s", now);
                mode = worker_has_hash(w, j->hash) ? 2 : 1;
            }
        }
    } else {
        j->hash[0] = '\0';               
    }

    msg_assign_job_t m;
    memset(&m, 0, sizeof m);
    m.job_id         = htonl(j->id);
    m.cores          = htonl(j->cores);
    m.ram_mb         = htonl(j->ram_mb);
    m.time_s         = htonl(j->time_s);
    m.gpu            = htonl(j->gpu);
    m.transfer_mode  = htonl(mode);
    m.file_size      = htonl(size);
    m.has_checkpoint = htonl(j->ckpt ? 1 : 0);         
    snprintf(m.path, sizeof m.path, "%s", j->path);
    snprintf(m.hash, sizeof m.hash, "%s", j->hash);

    if (send_msg(w->fd, MSG_S_ASSIGN_JOB, &m, sizeof m) < 0)
        return -1;
    if (ckpt_send(w->fd, w->id, j) < 0)        /* checkpoint before any binary data (14) */
        return -1;

    if (mode == 1) {
        if (send_file(w->fd, j->id, j->path, size) < 0) {
            log_line("SCHEDULER", "Job %u: sending %s to Worker %d failed", j->id, j->path, w->id);
            return -1;
        }
        cache_add(w, j->hash);
        log_line("SCHEDULER", "Job %u: sent %s (%u bytes, sha256 %.8s...) -> Worker %d",
                 j->id, j->path, size, j->hash, w->id);
    } else if (mode == 2) {
        log_line("SCHEDULER", "Job %u: %s already cached (sha256 %.8s...) on Worker %d, not sending",
                 j->id, j->path, j->hash, w->id);
    }
    return 0;
}
