#ifndef CLIENT_SESSION_H
#define CLIENT_SESSION_H
/* Connection to the scheduler and login (Sections 2C and 3). Owner: M3 */
#include <signal.h>
#include <stddef.h>
#include "protocol.h"

typedef struct {
    int         fd;                    
    char        user[MAX_USERNAME];    
    int         disc_port;             
    const char *fb_ip;                 
    int         fb_port;
} session_t;

/* Set by the SIGINT handler (Ctrl+C). The loops check it; nothing else touches it. */
extern volatile sig_atomic_t g_sigint;

/* Install the Ctrl+C handler WITHOUT SA_RESTART, so select()/sleep() wake up. */
void session_install_sigint(void);

/* 1 if s is 1..31 characters from letters, digits, '_', '-', '.'; else 0. */
int username_valid(const char *s);

/* Ask "Username: " until the input is valid. Returns 0, or -1 on EOF (Ctrl+D). */
int prompt_username(char *out, size_t cap);

/* Discovery (fallback address if needed), then TCP connect.
 * Prints the discovery outcome and "Connected to Scheduler.". Returns 0 or -1. */
int session_connect(session_t *s);

/* Make sure s->user is valid (prompting if it is empty or invalid), then send
 * MSG_C_LOGIN as the first message on s->fd and print "Logged in as <name>.".
 * Returns 0 or -1. */
int session_login(session_t *s);


/* The connection dropped: close the old socket, then keep trying (discovery, then
 * the fallback address, then TCP connect, then login with the saved username and
 * no prompt) until it works. Returns 0 once reconnected. The user gives up with Ctrl+C. */

int session_reconnect(session_t *s);
#endif