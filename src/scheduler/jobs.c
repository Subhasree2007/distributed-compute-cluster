/* Job helpers (owner: M1) */
#include "jobs.h"

const char *job_state_name(job_state_t s)
{
    static const char *names[] = {
        "WAITING", "QUEUED", "RUNNING", "COMPLETED",
        "FAILED", "CANCELLED", "LOST", "FAILED_PERMANENT",
    };
    return names[s];
}
