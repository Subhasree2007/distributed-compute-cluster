/* One function per client> command. Owner: M3 */
#include "commands.h"
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "events.h"
#include "net.h"
#include "protocol.h"

#define MAX_TOKENS 32
#define BIG        2147483647L

static const char *SUBMIT_USAGE =
    "Usage: submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]";


/* Split line into whitespace-separated tokens, in place. Returns the count, or -1 if too many. */
static int tokenize(char *line, char **argv)
{
    int argc = 0;
    char *p = line;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r')
            p++;
        if (!*p)
            break;
        if (argc == MAX_TOKENS)
            return -1;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r')
            p++;
        if (*p)
            *p++ = '\0';
    }
    return argc;
}

/* Whole decimal number in [min, max]. Returns 0 and sets *out, or -1. */
static int parse_uint(const char *s, long min, long max, uint32_t *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < min || v > max)
        return -1;
    *out = (uint32_t)v;
    return 0;
}

/* ---------- submit ---------- */

struct flag {
    const char *name;
    long        min, max;
    const char *hint;      
    int         required;
    int         seen;
    uint32_t    value;
};

static cmd_result_t cmd_submit(session_t *s, int argc, char **argv)
{
    if (argc < 2 || argv[1][0] == '-') {
        puts(SUBMIT_USAGE);
        return CMD_DONE;
    }
    if (strlen(argv[1]) >= MAX_PATH_LEN) {
        printf("[Client] Path is too long (max %d characters).\n", MAX_PATH_LEN - 1);
        return CMD_DONE;
    }

    struct flag flags[] = {
        { "-cores", 1, BIG, "a whole number >= 1", 1, 0, 0 },
        { "-ram",   1, BIG, "a whole number >= 1 (MB)", 1, 0, 0 },
        { "-time",  1, BIG, "a whole number >= 1 (seconds)", 1, 0, 0 },
        { "-prio",  1, 3,   "1, 2 or 3 (1 is highest)", 1, 0, 0 },
        { "-gpu",   0, BIG, "a whole number >= 0", 0, 0, 0 },
    };
    const size_t nflags = sizeof flags / sizeof flags[0];

    for (int i = 2; i < argc; i += 2) {
        struct flag *f = NULL;
        for (size_t k = 0; k < nflags; k++)
            if (strcmp(argv[i], flags[k].name) == 0)
                f = &flags[k];
        if (f == NULL) {
            printf("[Client] Unknown or unsupported flag '%s'.\n%s\n", argv[i], SUBMIT_USAGE);
            return CMD_DONE;
        }
        if (i + 1 >= argc) {
            printf("[Client] Flag %s needs a value.\n", f->name);
            return CMD_DONE;
        }
        if (parse_uint(argv[i + 1], f->min, f->max, &f->value) < 0) {
            printf("[Client] Invalid value '%s' for %s: expected %s.\n", argv[i + 1], f->name, f->hint);
            return CMD_DONE;
        }
        f->seen = 1;
    }
    for (size_t k = 0; k < nflags; k++) {
        if (flags[k].required && !flags[k].seen) {
            printf("[Client] Missing required flag %s.\n%s\n", flags[k].name, SUBMIT_USAGE);
            return CMD_DONE;
        }
    }

    /* All integers go on the wire in network byte order. */
    msg_submit_t m;
    memset(&m, 0, sizeof m);
    snprintf(m.path, sizeof m.path, "%s", argv[1]);
    m.cores  = htonl(flags[0].value);
    m.ram_mb = htonl(flags[1].value);
    m.time_s = htonl(flags[2].value);
    m.prio   = htonl(flags[3].value);
    m.gpu    = htonl(flags[4].value);

    if (send_msg(s->fd, MSG_C_SUBMIT, &m, sizeof m) < 0) {
        printf("[Client] Could not send the job to the scheduler.\n");
        return CMD_DONE;
    }
    return CMD_WAIT_ACK;
}

void commands_on_submit_ack(const void *buf, uint32_t len)
{
    ui_async_begin();
    if (len != sizeof(msg_submit_ack_t)) {
        printf("[Client] Malformed submit reply (%u bytes).\n", len);
        fflush(stdout);
        return;
    }
    msg_submit_ack_t a;
    memcpy(&a, buf, sizeof a);
    int32_t job_id = (int32_t)ntohl((uint32_t)a.job_id);
    int32_t status = (int32_t)ntohl((uint32_t)a.status);

    switch (status) {
    case SUBMIT_OK:
        printf("[Client] Job submitted.\n[Client] Job ID assigned: %d\n", job_id);
        break;
    case SUBMIT_QUEUE_FULL:
        printf("[Client] The job queue is full (QUEUE_FULL). The job was not submitted; try again later.\n");
        break;
    case SUBMIT_INVALID:
        printf("[Client] The scheduler rejected the job as invalid.\n");
        break;
    case SUBMIT_INTERNAL:
        printf("[Client] The scheduler hit an internal error. The job was not submitted.\n");
        break;
    default:
        printf("[Client] Submit failed (code %d).\n", status);
        break;
    }
    fflush(stdout);
}

/* ---------- commands the scheduler does not answer yet ---------- */

static cmd_result_t not_ready(const char *name)
{
    printf("[Client] '%s' is not supported by the scheduler yet.\n", name);
    return CMD_DONE;
}

static cmd_result_t cmd_nodes(session_t *s, int argc, char **argv)
{
    (void)s; (void)argc; (void)argv;
    return not_ready("nodes");              
}

static int need_job_id(const char *usage, int argc, char **argv, uint32_t *id)
{
    if (argc < 2 || parse_uint(argv[1], 1, BIG, id) < 0) {
        printf("Usage: %s\n", usage);
        return -1;
    }
    return 0;
}

static cmd_result_t cmd_status(session_t *s, int argc, char **argv)
{
    (void)s;
    uint32_t id;
    if (need_job_id("status <job_id>", argc, argv, &id) < 0)
        return CMD_DONE;
    return not_ready("status");             
}

static cmd_result_t cmd_cancel(session_t *s, int argc, char **argv)
{
    (void)s;
    uint32_t id;
    if (need_job_id("cancel <job_id>", argc, argv, &id) < 0)
        return CMD_DONE;
    return not_ready("cancel");             
}

static cmd_result_t cmd_logs(session_t *s, int argc, char **argv)
{
    (void)s;
    uint32_t id;
    if (need_job_id("logs <job_id> [-f]", argc, argv, &id) < 0)
        return CMD_DONE;
    if (argc > 2 && strcmp(argv[2], "-f") != 0) {
        printf("Usage: logs <job_id> [-f]\n");
        return CMD_DONE;
    }
    return not_ready("logs");               
}

/* ---------- misc ---------- */

static cmd_result_t cmd_help(session_t *s, int argc, char **argv)
{
    (void)s; (void)argc; (void)argv;
    puts("Commands:\n"
         "  nodes\n"
         "  submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]\n"
         "  status <job_id>\n"
         "  logs <job_id> [-f]\n"
         "  cancel <job_id>\n"
         "  help\n"
         "  exit");
    return CMD_DONE;
}

static cmd_result_t cmd_exit(session_t *s, int argc, char **argv)
{
    (void)s; (void)argc; (void)argv;
    return CMD_QUIT;
}

/* ---------- dispatch ---------- */

typedef cmd_result_t (*cmd_fn)(session_t *, int, char **);

static const struct { const char *name; cmd_fn fn; } table[] = {
    { "help",   cmd_help   },
    { "exit",   cmd_exit   },
    { "quit",   cmd_exit   },
    { "nodes",  cmd_nodes  },
    { "submit", cmd_submit },
    { "status", cmd_status },
    { "logs",   cmd_logs   },
    { "cancel", cmd_cancel },
};

cmd_result_t commands_run(session_t *s, char *line)
{
    char *argv[MAX_TOKENS];
    int argc = tokenize(line, argv);
    if (argc < 0) {
        printf("[Client] Too many words on one line.\n");
        return CMD_DONE;
    }
    if (argc == 0)
        return CMD_DONE;                    

    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (strcmp(argv[0], table[i].name) == 0)
            return table[i].fn(s, argc, argv);

    printf("[Client] Unknown command '%s'. Type 'help'.\n", argv[0]);
    return CMD_DONE;
}