/* [Event] messages pushed to clients (owner: M1) */
#include <arpa/inet.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "conn.h"
#include "events.h"
#include "protocol.h"

static void send_event(const char *user, uint32_t job_id, const char *fmt, va_list ap)
{
    msg_event_t e;
    memset(&e, 0, sizeof e);
    e.job_id = htonl(job_id);
    vsnprintf(e.text, sizeof e.text, fmt, ap);
    conn_send_to_user(user, MSG_S_EVENT, &e, sizeof e);
}

void events_to_owner(const job_t *j, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    send_event(j->user, j->id, fmt, ap);
    va_end(ap);
}

void events_to_user(const char *user, uint32_t job_id, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    send_event(user, job_id, fmt, ap);
    va_end(ap);
}

void events_log_end(const job_t *j)
{
    conn_forward_log(j->id, NULL, 0, LOG_END);
}
