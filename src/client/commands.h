#ifndef CLIENT_COMMANDS_H
#define CLIENT_COMMANDS_H
/* Parsing and sending of client> commands (Section 3). Owner: M3 */
#include <stdint.h>
#include "session.h"

typedef enum {
    CMD_DONE,                               
    CMD_WAIT_ACK,   
    CMD_QUIT,                                             
} cmd_result_t;

cmd_result_t commands_run(session_t *s, char *line);

void commands_on_submit_ack(const void *buf, uint32_t len);
#endif