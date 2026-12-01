#ifndef CLIENT_REPL_H
#define CLIENT_REPL_H
/* The client> loop: stdin and the scheduler socket together. Owner: M3 */
#include "session.h"

int repl_run(session_t *s);
#endif
