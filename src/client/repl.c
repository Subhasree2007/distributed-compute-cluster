/* The client> loop. Owner: M3 */
#include "repl.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>
#include "commands.h"
#include "events.h"
#include "net.h"
#include "protocol.h"

#define ACK_WAIT_MS  5000
#define LINE_CAP     1024
#define RECV_CAP     (128 * 1024)

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

int repl_run(session_t *s)
{
    static char msg[RECV_CAP];
    char   inbuf[LINE_CAP];
    size_t inlen = 0;
    int    pending = 0;          /* 1 = waiting for the scheduler's reply */
    int    eof = 0;              /* stdin closed (Ctrl+D or end of piped input) */
    long   deadline = 0;

    ui_prompt();
    for (;;) {
        /* 1. Run complete lines that are already buffered, unless we are waiting. */
        while (!pending) {
            char *nl = memchr(inbuf, '\n', inlen);
            if (nl == NULL) {
                if (inlen == sizeof inbuf) {        
                    printf("[Client] Line too long, ignored.\n");
                    inlen = 0;
                    ui_prompt();
                }
                break;
            }
            *nl = '\0';
            size_t rest = inlen - (size_t)(nl - inbuf) - 1;
            ui_line_entered();
            cmd_result_t r = commands_run(s, inbuf);
            memmove(inbuf, nl + 1, rest);
            inlen = rest;

            if (r == CMD_QUIT)
                return 0;
            if (r == CMD_WAIT_ACK) {
                pending = 1;
                deadline = now_ms() + ACK_WAIT_MS;
            } else {
                ui_prompt();
            }
        }
        if (eof && !pending) {
            if (isatty(STDIN_FILENO))
                putchar('\n');                     
            return 0;
        }

        /* 2. Wait for the scheduler, and for the keyboard unless we are waiting for a reply. */
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(s->fd, &rs);
        int maxfd = s->fd;
        if (!pending && !eof)
            FD_SET(STDIN_FILENO, &rs);

        struct timeval tv, *tvp = NULL;
        if (pending) {
            long left = deadline - now_ms();
            if (left < 0)
                left = 0;
            tv.tv_sec = left / 1000;
            tv.tv_usec = (left % 1000) * 1000;
            tvp = &tv;
        }

        int r = select(maxfd + 1, &rs, NULL, NULL, tvp);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            perror("select");
            return 1;
        }
        if (r == 0) {                               
            ui_async_begin();
            printf("[Client] No reply from the scheduler (timed out).\n");
            pending = 0;
            ui_prompt();
            continue;
        }

        if (FD_ISSET(STDIN_FILENO, &rs)) {
            ssize_t n = read(STDIN_FILENO, inbuf + inlen, sizeof inbuf - inlen);
            if (n > 0) {
                inlen += (size_t)n;
            } else if (n == 0 || errno != EINTR) {
                eof = 1;                            
                if (inlen > 0 && inlen < sizeof inbuf)
                    inbuf[inlen++] = '\n';
            }
        }

        
        if (FD_ISSET(s->fd, &rs)) {
            uint32_t type, len;
            int rc = recv_msg(s->fd, &type, msg, sizeof msg, &len);
            if (rc == -2) {                         
                ui_async_begin();
                printf("[Client] Ignored a message that was too large to handle.\n");
                if (!pending)
                    ui_prompt();
                continue;
            }
            if (rc != 0) {
                ui_async_begin();
                printf("[Client] Connection to scheduler lost.\n");
                if (pending) {
                    pending = 0;
                    printf("[Client] No reply was received for your last command; "
                           "it may or may not have been processed.\n");
                }
                if (session_reconnect(s) < 0)
                    return 1;
                ui_prompt();
                continue;
            }
            switch (type) {
            case MSG_S_EVENT:
                events_handle(msg, len);
                break;
            case MSG_S_SUBMIT_ACK:
                commands_on_submit_ack(msg, len);
                pending = 0;
                break;
            default:
                ui_async_begin();
                printf("[Client] Ignoring unexpected message type %u.\n", type);
                fflush(stdout);
                break;
            }
            if (!pending)
                ui_prompt();
        }
    }
}