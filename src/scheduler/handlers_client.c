/* Handlers for messages sent by clients (owner: M1) */
#include <stdio.h>
#include <string.h>
#include "handlers.h"
#include "log.h"
#include "protocol.h"

static int on_login(conn_t *c, const void *buf, uint32_t len)
{
    if (len != sizeof(msg_login_t) || c->kind != CONN_UNKNOWN) return -1;
    msg_login_t l;
    memcpy(&l, buf, sizeof l);
    l.username[MAX_USERNAME - 1] = '\0';
    snprintf(c->user, sizeof c->user, "%s", l.username);
    c->kind = CONN_CLIENT;
    log_line("SCHEDULER", "Client '%s' logged in", c->user);
    return 0;
}

int handlers_client_msg(conn_t *c, uint32_t type, const void *buf, uint32_t len)
{
    switch (type) {
    case MSG_C_LOGIN: return on_login(c, buf, len);
    default:
        log_line("SCHEDULER", "Client message type %u not handled yet", type);
        return 0;
    }
}

void handlers_client_disconnect(conn_t *c)
{
    log_line("SCHEDULER", "Client '%s' disconnected", c->user);
}
