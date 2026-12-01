/* Binary send and per-worker cache-hash tracking (Section 13). Owner: M3 */
#ifndef SCHED_TRANSFER_H
#define SCHED_TRANSFER_H
#include <stdint.h>
#include "jobs.h"
#include "workers.h"

/* Call once when a job is created. Fills j->hash (SHA-256 hex) if j->path is a
 * readable regular file given with a '/' in it; leaves it "" otherwise, which
 * means "run by name, no transfer". Needed before worker choice so the cache
 * tiebreaker can use it. */
void transfer_prepare_job(job_t *j);

/* 1 if worker w holds a program with this hash (hash must not be ""). */
int  worker_has_hash(const worker_t *w, const char *hash);

/* Send MSG_S_ASSIGN_JOB for j to w: mode 0 (run by name), 1 (file follows in
 * MSG_S_BINARY_DATA chunks) or 2 (w already has it). Returns 0, or -1 if a send failed
 * (the caller treats the worker as unreachable). */
int  transfer_send_job(worker_t *w, job_t *j);

/* MSG_W_CACHE_REPORT: w's full list of cached hashes; replaces what we knew.
 * MSG_W_CACHE_MISS: w says a file we thought it had is gone; forget that hash.
 * Both return 0, or -1 for a malformed message (close the connection). */
int  transfer_on_cache_report(worker_t *w, const void *buf, uint32_t len);
int  transfer_on_cache_miss(worker_t *w, const void *buf, uint32_t len);

/* Forget everything about w's cache (call when a worker slot is (re)registered). */
void transfer_worker_reset(worker_t *w);
#endif
