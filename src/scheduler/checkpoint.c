/* Job checkpoints kept by the scheduler (Section 14). Owner: M2
 *
 * A worker sends MSG_W_CHECKPOINT each time a running job saves its progress.
 * The scheduler keeps only the newest one per job, so the job can resume from
 * it after a migrate, a preemption or a dead worker. */
#include "checkpoint.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

void ckpt_store(job_t *j, uint32_t seq, const char *data, uint32_t len)
{
    char *copy = malloc(len ? len : 1);
    if (!copy) return;                         /* keep the older checkpoint */
    memcpy(copy, data, len);
    free(j->ckpt);
    j->ckpt     = copy;
    j->ckpt_len = len;
    j->ckpt_seq = seq;
    j->ckpt_at  = time(NULL);
}