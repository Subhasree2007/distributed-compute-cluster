/* Recurring (cron) jobs (Section 12). Owner: M3 */
#ifndef SCHED_CRON_H
#define SCHED_CRON_H
#include <stddef.h>
#include <stdint.h>

#define MAX_CRONS 256

uint32_t cron_register(const char *user, const char *path, uint32_t cores, uint32_t ram_mb,
                       uint32_t gpu, uint32_t time_s, uint32_t prio, int preemptible,
                       uint32_t group_id, uint32_t every_s);

void cron_tick(void);

int  cron_cancel(uint32_t id, const char *requested_by, char *text, size_t text_len);

int  cron_send_list(int fd);
#endif
