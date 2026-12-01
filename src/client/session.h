#ifndef CLIENT_SESSION_H
#define CLIENT_SESSION_H
/* Connection to the scheduler and login (Sections 2C and 3). Owner: M3 */
#include <stddef.h>
#include "protocol.h"

typedef struct {
    int         fd;                    /* scheduler socket, -1 when not connected */
    char        user[MAX_USERNAME];    /* "" until known (from -user or the prompt) */
    int         disc_port;             /* UDP discovery port                      */
    const char *fb_ip;                 /* fallback address, NULL if none given    */
    int         fb_port;
} session_t;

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
int session_reconnect(session_t *s);
#endif