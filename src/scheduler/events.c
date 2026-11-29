/* [Event] messages pushed to a job's owner (owner: M1) */
#include <arpa/inet.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "conn.h"
#include "events.h"
#include "protocol.h"

void events_to_owner(const job_t *j, const char *fmt, ...)
{
    msg_event_t e;
    memset(&e, 0, sizeof e);
    e.job_id = htonl(j->id);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e.text, sizeof e.text, fmt, ap);
    va_end(ap);
    conn_send_to_user(j->user, MSG_S_EVENT, &e, sizeof e);
}
