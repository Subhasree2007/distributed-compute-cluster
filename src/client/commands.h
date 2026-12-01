#ifndef CLIENT_COMMANDS_H
#define CLIENT_COMMANDS_H
/* Parsing, sending and reply display for client> commands (Section 3). Owner: M3 */
#include <stdint.h>
#include "session.h"

typedef enum {
    CMD_DONE,        
    CMD_WAIT_ACK,    
    CMD_FOLLOW,      
    CMD_QUIT,                                                 
} cmd_result_t;

/* Run one command line. The line is modified in place (it gets tokenized). */
cmd_result_t commands_run(session_t *s, char *line);

/* A reply from the scheduler (anything except MSG_S_EVENT): print it.
 * Returns 1 when the request we were waiting for is now complete, 0 if more
 * is coming (log chunks) or the message was not for us. */
int commands_on_message(uint32_t type, const void *buf, uint32_t len);

/* 1 while `logs -f` is active. */
int commands_following(void);

/* Ctrl+C during `logs -f`: tell the scheduler to stop sending. */
void commands_stop_follow(session_t *s);

/* The connection was replaced: forget any half-finished request. */
void commands_on_reconnect(void);
#endif
