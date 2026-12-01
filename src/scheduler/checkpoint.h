/* Job checkpoints kept by the scheduler (Section 14). Owner: M2 */
#ifndef SCHED_CHECKPOINT_H
#define SCHED_CHECKPOINT_H
#include <stdint.h>
#include "jobs.h"

/* Keep `len` bytes as job j's newest checkpoint, number `seq`. */
void ckpt_store(job_t *j, uint32_t seq, const char *data, uint32_t len);
#endif