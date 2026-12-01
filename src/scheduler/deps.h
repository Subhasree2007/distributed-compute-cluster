/* Job dependencies and groups (Section 8). Owner: M3 */
#ifndef SCHED_DEPS_H
#define SCHED_DEPS_H
#include <stdint.h>
#include "jobs.h"


int  deps_resolve(const char *user, const uint32_t *wire, uint32_t n, uint32_t *out, int *nout);

void deps_attach(job_t *j, const uint32_t *ids, int n);

void deps_update(void);
#endif
