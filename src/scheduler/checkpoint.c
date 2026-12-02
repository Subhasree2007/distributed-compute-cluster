/* Job checkpoints kept by the scheduler (Section 14). Owner: M2
 *
 * A worker sends MSG_W_CHECKPOINT each time a running job saves its progress.
 * The scheduler keeps only the newest one per job, so the job can resume from
 * it after a migrate, a preemption or a dead worker. */
#include "checkpoint.h"
#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "log.h"
#include "net.h"
#include "protocol.h"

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

int ckpt_send(int fd, int worker_id, const job_t *j)
{
    if (!j->ckpt) return 0;
    static char buf[sizeof(msg_checkpoint_t) + MAX_CKPT_LEN];
    msg_checkpoint_t h = { htonl(j->id), htonl(j->ckpt_seq), htonl(j->ckpt_len) };
    memcpy(buf, &h, sizeof h);
    memcpy(buf + sizeof h, j->ckpt, j->ckpt_len);
    if (send_msg(fd, MSG_S_CHECKPOINT, buf, (uint32_t)(sizeof h + j->ckpt_len)) < 0) return -1;
    log_line("SCHEDULER", "Job %u: sent checkpoint #%u (%u bytes) -> Worker %d",
             j->id, j->ckpt_seq, j->ckpt_len, worker_id);
    return 0;
}