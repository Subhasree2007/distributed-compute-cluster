/* Job checkpoints kept by the scheduler (Section 14). Owner: M2 */
#ifndef SCHED_CHECKPOINT_H
#define SCHED_CHECKPOINT_H
#include <stdint.h>
#include "jobs.h"

/* Keep `len` bytes as job j's newest checkpoint, number `seq`. */
void ckpt_store(job_t *j, uint32_t seq, const char *data, uint32_t len);
/* Right after MSG_S_ASSIGN_JOB (with has_checkpoint = 1) and before any binary
 * data: send j's saved checkpoint to worker `worker_id` on `fd`.
 * Does nothing if j has none. 0 ok, -1 if the send failed. */
int  ckpt_send(int fd, int worker_id, const job_t *j);
#endif