#ifndef CLIENT_REPL_H
#define CLIENT_REPL_H
/* The client> loop: stdin and the scheduler socket together. Owner: M3 */
#include "session.h"

/* Returns 0 when the user quits (exit or Ctrl+D), 1 if the scheduler connection was lost. */
int repl_run(session_t *s);
#endif