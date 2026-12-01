/* One function per command (owner: M3) */
/* One function per client> command, and the display of every reply. Owner: M3 */
#include "commands.h"
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "events.h"
#include "net.h"
#include "protocol.h"

#define MAX_TOKENS 32
#define BIG        2147483647L

static const char *SUBMIT_USAGE =
    "Usage: submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]\n"
    "              [-depends-on <id|g<group>,...>] [-group <id>] [-preemptible] [-every <sec>]";

/* State of the request that is waiting for an answer. */
static char dep_desc[160];          
static int  logs_active;            
static int  logs_follow;
static uint32_t logs_job;
static int  logs_last_nl = 1;       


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

/* "1,2,g3" -> deps[]. Job ids as they are, groups with DEP_GROUP_FLAG.
 * Fills dep_desc for the "WAITING on ..." line. Returns 0 or -1 (message printed). */
static int parse_deps(const char *list, uint32_t *deps, uint32_t *n)
{
    char buf[256];
    if (strlen(list) >= sizeof buf) {
        printf("[Client] The -depends-on list is too long.\n");
        return -1;
    }
    snprintf(buf, sizeof buf, "%s", list);
    dep_desc[0] = '\0';
    size_t used = 0;
    *n = 0;
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        int is_group = (tok[0] == 'g');
        uint32_t id;
        if (parse_uint(tok + is_group, 1, BIG, &id) < 0) {
            printf("[Client] Bad dependency '%s': use a job id like 3, or a group like g2.\n", tok);
            return -1;
        }
        if (*n == MAX_SUBMIT_DEPS) {
            printf("[Client] At most %d dependencies are allowed.\n", MAX_SUBMIT_DEPS);
            return -1;
        }
        deps[(*n)++] = is_group ? (DEP_GROUP_FLAG | id) : id;
        if (used < sizeof dep_desc)
            used += (size_t)snprintf(dep_desc + used, sizeof dep_desc - used, "%s%s %u",
                                     used ? ", " : "", is_group ? "group" : "Job", id);
    }
    if (*n == 0) {
        printf("[Client] -depends-on needs at least one job id.\n");
        return -1;
    }
    return 0;
}

static const char *job_state_str(uint32_t s)
{
    static const char *n[] = { "WAITING", "QUEUED", "RUNNING", "COMPLETED", "FAILED",
                               "CANCELLED", "LOST", "FAILED_PERMANENT" };
    return s < sizeof n / sizeof n[0] ? n[s] : "UNKNOWN";
}

static const char *worker_state_str(uint32_t s)
{
    static const char *n[] = { "ALIVE", "SUSPECTED", "DEAD", "DRAINING" };
    return s < sizeof n / sizeof n[0] ? n[s] : "UNKNOWN";
}

/* Resolve paths containing '/' via realpath() so the scheduler finds them
 * regardless of working directory; pass bare names (e.g. "ls") unchanged. */
static int resolve_submit_path(const char *raw, char *out, size_t out_sz)
{
    if (strchr(raw, '/') == NULL) {
        if (strlen(raw) >= out_sz) {
            printf("[Client] Path is too long (max %zu characters).\n", out_sz - 1);
            return -1;
        }
        snprintf(out, out_sz, "%s", raw);
        return 0;
    }

    char resolved[PATH_MAX];
    if (realpath(raw, resolved) == NULL) {
        printf("[Client] Cannot resolve '%s': %s.\n", raw, strerror(errno));
        return -1;
    }
    if (strlen(resolved) >= out_sz) {
        printf("[Client] Resolved path is too long (max %zu characters).\n", out_sz - 1);
        return -1;
    }
    snprintf(out, out_sz, "%s", resolved);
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
    char bin_path[MAX_PATH_LEN];
    if (resolve_submit_path(argv[1], bin_path, sizeof bin_path) < 0){
        return CMD_DONE;
    }

    struct flag flags[] = {
        { "-cores", 1, BIG, "a whole number >= 1", 1, 0, 0 },
        { "-ram",   1, BIG, "a whole number >= 1 (MB)", 1, 0, 0 },
        { "-time",  1, BIG, "a whole number >= 1 (seconds)", 1, 0, 0 },
        { "-prio",  1, 3,   "1, 2 or 3 (1 is highest)", 1, 0, 0 },
        { "-gpu",   0, BIG, "a whole number >= 0", 0, 0, 0 },
        { "-group", 1, BIG, "a positive group id", 0, 0, 0 },
        { "-every", 1, BIG, "a whole number >= 1 (seconds)", 0, 0, 0 },
    };
    const size_t nflags = sizeof flags / sizeof flags[0];
    uint32_t deps[MAX_SUBMIT_DEPS], ndeps = 0, preemptible = 0;
    dep_desc[0] = '\0';

    for (int i = 2; i < argc; ) {
        if (strcmp(argv[i], "-preemptible") == 0) {       /* the only flag without a value */
            preemptible = 1;
            i++;
            continue;
        }
        int is_deps = strcmp(argv[i], "-depends-on") == 0;
        struct flag *f = NULL;
        for (size_t k = 0; k < nflags; k++)
            if (strcmp(argv[i], flags[k].name) == 0)
                f = &flags[k];
        if (f == NULL && !is_deps) {
            printf("[Client] Unknown flag '%s'.\n%s\n", argv[i], SUBMIT_USAGE);
            dep_desc[0] = '\0';
            return CMD_DONE;
        }
        if (i + 1 >= argc) {
            printf("[Client] Flag %s needs a value.\n", argv[i]);
            dep_desc[0] = '\0';
            return CMD_DONE;
        }
        if (is_deps) {
            if (parse_deps(argv[i + 1], deps, &ndeps) < 0)
                return CMD_DONE;
        } else if (parse_uint(argv[i + 1], f->min, f->max, &f->value) < 0) {
            printf("[Client] Invalid value '%s' for %s: expected %s.\n", argv[i + 1], f->name, f->hint);
            dep_desc[0] = '\0';
            return CMD_DONE;
        } else {
            f->seen = 1;
        }
        i += 2;
    }
    for (size_t k = 0; k < nflags; k++) {
        if (flags[k].required && !flags[k].seen) {
            printf("[Client] Missing required flag %s.\n%s\n", flags[k].name, SUBMIT_USAGE);
            dep_desc[0] = '\0';
            return CMD_DONE;
        }
    }
    if (flags[6].seen && ndeps > 0) {
        printf("[Client] -every cannot be combined with -depends-on.\n");
        dep_desc[0] = '\0';
        return CMD_DONE;
    }

    /* All integers go on the wire in network byte order. */
    msg_submit_t m;
    memset(&m, 0, sizeof m);
    snprintf(m.path, sizeof m.path, "%s", bin_path);
    m.cores       = htonl(flags[0].value);
    m.ram_mb      = htonl(flags[1].value);
    m.time_s      = htonl(flags[2].value);
    m.prio        = htonl(flags[3].value);
    m.gpu         = htonl(flags[4].value);
    m.group_id    = htonl(flags[5].value);
    m.every_s     = htonl(flags[6].value);
    m.preemptible = htonl(preemptible);
    m.ndeps       = htonl(ndeps);
    for (uint32_t d = 0; d < ndeps; d++)
        m.deps[d] = htonl(deps[d]);

    if (send_msg(s->fd, MSG_C_SUBMIT, &m, sizeof m) < 0) {
        printf("[Client] Could not send the job to the scheduler.\n");
        dep_desc[0] = '\0';
        return CMD_DONE;
    }
    return CMD_WAIT_ACK;
}

static void on_submit_ack(const void *buf, uint32_t len)
{
    ui_async_begin();
    if (len != sizeof(msg_submit_ack_t)) {
        printf("[Client] Malformed submit reply (%u bytes).\n", len);
        return;
    }
    msg_submit_ack_t a;
    memcpy(&a, buf, sizeof a);
    int32_t job_id = (int32_t)ntohl((uint32_t)a.job_id);
    int32_t status = (int32_t)ntohl((uint32_t)a.status);

    switch (status) {
    case SUBMIT_OK:
        if (dep_desc[0])
            printf("[Client] Job submitted (WAITING on %s).\n", dep_desc);
        else
            printf("[Client] Job submitted.\n");
        printf("[Client] Job ID assigned: %d\n", job_id);
        break;
    case SUBMIT_OK_CRON:
        printf("[Client] Recurring template registered.\n[Client] Cron template ID assigned: %d\n", job_id);
        break;
    case SUBMIT_QUEUE_FULL:
        printf("[Client] The job queue is full (QUEUE_FULL). The job was not submitted; try again later.\n");
        break;
    case SUBMIT_INVALID:
        printf("[Client] The scheduler rejected the job as invalid.\n");
        break;
    case SUBMIT_BAD_DEP:
        printf("[Client] Rejected: a job or group in -depends-on does not exist.\n");
        break;
    case SUBMIT_INTERNAL:
        printf("[Client] The scheduler hit an internal error. The job was not submitted.\n");
        break;
    default:
        printf("[Client] Submit failed (code %d).\n", status);
        break;
    }
    dep_desc[0] = '\0';
}

/* ---------- requests that carry only a number ---------- */

static int need_id(const char *usage, int argc, char **argv, uint32_t *id)
{
    if (argc != 2 || parse_uint(argv[1], 1, BIG, id) < 0) {
        printf("Usage: %s\n", usage);
        return -1;
    }
    return 0;
}

static cmd_result_t send_id(session_t *s, uint32_t type, uint32_t id)
{
    msg_job_ref_t r = { htonl(id) };            /* msg_cron_ref_t has the same layout */
    if (send_msg(s->fd, type, &r, sizeof r) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return CMD_DONE;
    }
    return CMD_WAIT_ACK;
}

static cmd_result_t cmd_status(session_t *s, int argc, char **argv)
{
    uint32_t id;
    return need_id("status <job_id>", argc, argv, &id) < 0 ? CMD_DONE : send_id(s, MSG_C_STATUS, id);
}

static cmd_result_t cmd_cancel(session_t *s, int argc, char **argv)
{
    uint32_t id;
    return need_id("cancel <job_id>", argc, argv, &id) < 0 ? CMD_DONE : send_id(s, MSG_C_CANCEL, id);
}

static cmd_result_t cmd_migrate(session_t *s, int argc, char **argv)
{
    uint32_t id;
    return need_id("migrate <job_id>", argc, argv, &id) < 0 ? CMD_DONE : send_id(s, MSG_C_MIGRATE, id);
}

static cmd_result_t cmd_cancel_cron(session_t *s, int argc, char **argv)
{
    uint32_t id;
    return need_id("cancel-cron <template_id>", argc, argv, &id) < 0 ? CMD_DONE
                                                                     : send_id(s, MSG_C_CANCEL_CRON, id);
}

static cmd_result_t cmd_nodes(session_t *s, int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("Usage: nodes\n");
        return CMD_DONE;
    }
    if (send_msg(s->fd, MSG_C_NODES, NULL, 0) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return CMD_DONE;
    }
    return CMD_WAIT_ACK;
}

static cmd_result_t cmd_crons(session_t *s, int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        printf("Usage: crons\n");
        return CMD_DONE;
    }
    if (send_msg(s->fd, MSG_C_CRONS, NULL, 0) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return CMD_DONE;
    }
    return CMD_WAIT_ACK;
}

static cmd_result_t cmd_logs(session_t *s, int argc, char **argv)
{
    uint32_t id;
    int follow = 0;
    if (argc < 2 || argc > 3 || parse_uint(argv[1], 1, BIG, &id) < 0 ||
        (argc == 3 && strcmp(argv[2], "-f") != 0)) {
        printf("Usage: logs <job_id> [-f]\n");
        return CMD_DONE;
    }
    follow = (argc == 3);

    msg_logs_req_t r = { htonl(id), htonl((uint32_t)follow) };
    if (send_msg(s->fd, MSG_C_LOGS, &r, sizeof r) < 0) {
        printf("[Client] Could not send the request to the scheduler.\n");
        return CMD_DONE;
    }
    logs_active = 1;
    logs_follow = follow;
    logs_job = id;
    logs_last_nl = 1;
    if (follow)
        printf("[Client] Following Job %u. Press Ctrl+C to stop.\n", id);
    return follow ? CMD_FOLLOW : CMD_WAIT_ACK;
}

int commands_following(void)
{
    return logs_active && logs_follow;
}

void commands_stop_follow(session_t *s)
{
    if (!logs_active)
        return;
    msg_job_ref_t r = { htonl(logs_job) };
    send_msg(s->fd, MSG_C_LOGS_STOP, &r, sizeof r);
    logs_active = 0;
    if (!logs_last_nl)
        putchar('\n');
}

void commands_on_reconnect(void)
{
    logs_active = 0;
    dep_desc[0] = '\0';
}

/* ---------- display of replies ---------- */

static void show_reply(const void *buf, uint32_t len)
{
    ui_async_begin();
    if (len != sizeof(msg_reply_t)) {
        printf("[Client] Malformed reply (%u bytes).\n", len);
        return;
    }
    msg_reply_t r;
    memcpy(&r, buf, sizeof r);
    r.text[sizeof r.text - 1] = '\0';
    printf("[Client] %s\n", r.text);
}

static void show_nodes(const void *buf, uint32_t len)
{
    ui_async_begin();
    uint32_t count = 0;
    if (len < sizeof(msg_nodes_t)) {
        printf("[Client] Malformed nodes reply.\n");
        return;
    }
    memcpy(&count, buf, sizeof count);
    count = ntohl(count);
    if (count > (len - sizeof(msg_nodes_t)) / sizeof(msg_node_t)) {
        printf("[Client] Malformed nodes reply (%u workers announced).\n", count);
        return;
    }
    const char *p = (const char *)buf + sizeof(msg_nodes_t);
    printf("--- Cluster Status ---\n");
    printf("%-6s %-10s %-17s %-17s %-15s %s\n", "ID", "Status", "Cores (Free/Total)",
           "RAM (Free/Total)", "GPU (Free/Total)", "Jobs");
    for (uint32_t i = 0; i < count; i++) {
        msg_node_t n;
        memcpy(&n, p + i * sizeof n, sizeof n);
        char cores[24], ram[24], gpu[24];
        snprintf(cores, sizeof cores, "%u / %u", ntohl(n.free_cores), ntohl(n.total_cores));
        snprintf(ram, sizeof ram, "%u / %u", ntohl(n.free_ram), ntohl(n.total_ram));
        snprintf(gpu, sizeof gpu, "%u / %u", ntohl(n.free_gpu), ntohl(n.total_gpu));
        printf("%-6u %-10s %-18s %-17s %-15s %u\n", ntohl(n.worker_id),
               worker_state_str(ntohl(n.state)), cores, ram, gpu, ntohl(n.running_jobs));
    }
    if (count == 0)
        printf("(no workers connected)\n");
    printf("----------------------\n");
}

static void show_status(const void *buf, uint32_t len)
{
    ui_async_begin();
    if (len != sizeof(msg_status_t)) {
        printf("[Client] Malformed status reply (%u bytes).\n", len);
        return;
    }
    msg_status_t s;
    memcpy(&s, buf, sizeof s);
    if (!ntohl(s.found)) {
        printf("[Client] No such job.\n");
        return;
    }
    s.user[sizeof s.user - 1] = '\0';
    s.path[sizeof s.path - 1] = '\0';
    s.diagnosis[sizeof s.diagnosis - 1] = '\0';

    uint32_t id = ntohl(s.job_id), st = ntohl(s.state), wid = ntohl(s.worker_id);
    int running = (st == JOB_RUNNING);
    int finished = (st == JOB_COMPLETED || st == JOB_FAILED || st == JOB_CANCELLED ||
                    st == JOB_FAILED_PERMANENT);

    printf("Job %u [%s]\n", id, job_state_str(st));
    printf("- User: %s\n", s.user);
    printf("- Command: %s\n", s.path);
    printf("- Request: %u cores, %uMB RAM, %u GPU, %us limit, priority %u\n", ntohl(s.cores),
           ntohl(s.ram_mb), ntohl(s.gpu), ntohl(s.time_s), ntohl(s.prio));
    printf("- Attempts used: %u of %d\n", ntohl(s.attempts), MAX_ATTEMPTS);
    if (running) {
        printf("- Current RAM: %uMB / %uMB Limit\n", ntohl(s.cur_ram_mb), ntohl(s.ram_mb));
        printf("- Page Faults: %u\n", ntohl(s.page_faults));
        printf("- CPU Time: %.1fs\n", ntohl(s.cpu_time_ms) / 1000.0);
    }
    if (finished) {
        printf("- Peak RAM: %uMB\n", ntohl(s.peak_ram_mb));
        printf("- CPU Time: %.1fs\n", ntohl(s.cpu_time_ms) / 1000.0);
        if (st != JOB_CANCELLED)
            printf("- Exit code: %d\n", (int)(int32_t)ntohl((uint32_t)s.exit_code));
    }
    if (s.diagnosis[0])
        printf("- Diagnosis: %s\n", s.diagnosis);
    if (ntohl(s.ckpt_seq))
        printf("- Checkpoint: #%u, %u bytes, %us old\n", ntohl(s.ckpt_seq), ntohl(s.ckpt_size),
               ntohl(s.ckpt_age_s));
    if (wid)
        printf("[Job %u] Assigned to: Worker %u\n", id, wid);
    else
        printf("[Job %u] Assigned to: None\n", id);
}

static void show_crons(const void *buf, uint32_t len)
{
    ui_async_begin();
    uint32_t count = 0;
    if (len < sizeof(msg_crons_t)) {
        printf("[Client] Malformed crons reply.\n");
        return;
    }
    memcpy(&count, buf, sizeof count);
    count = ntohl(count);
    if (count > (len - sizeof(msg_crons_t)) / sizeof(msg_cron_t)) {
        printf("[Client] Malformed crons reply (%u templates announced).\n", count);
        return;
    }
    if (count == 0) {
        printf("No recurring jobs.\n");
        return;
    }
    const char *p = (const char *)buf + sizeof(msg_crons_t);
    printf("%-6s %-10s %-6s %-12s %s\n", "ID", "Every (s)", "Runs", "User", "Command");
    for (uint32_t i = 0; i < count; i++) {
        msg_cron_t c;
        memcpy(&c, p + i * sizeof c, sizeof c);
        c.user[sizeof c.user - 1] = '\0';
        c.path[sizeof c.path - 1] = '\0';
        printf("%-6u %-10u %-6u %-12s %s\n", ntohl(c.template_id), ntohl(c.every_s), ntohl(c.runs),
               c.user, c.path);
    }
}

/* One MSG_S_LOG_DATA chunk: header, then the output text. */
static int show_log_data(const void *buf, uint32_t len)
{
    msg_log_data_t h;
    if (len < sizeof h)
        return 0;
    memcpy(&h, buf, sizeof h);
    uint32_t job = ntohl(h.job_id), n = ntohl(h.len), flags = ntohl(h.flags);
    if (!logs_active || job != logs_job)
        return 0;                               /* stale chunk after Ctrl+C or a reconnect */
    if (n > len - sizeof h)
        n = len - (uint32_t)sizeof h;

    if (n > 0) {
        const char *text = (const char *)buf + sizeof h;
        fwrite(text, 1, n, stdout);
        logs_last_nl = (text[n - 1] == '\n');
    }
    if (flags & LOG_END) {
        if (!logs_last_nl)
            putchar('\n');
        if (logs_follow)
            printf("-- Job %u finished --\n", job);
        logs_active = 0;
        fflush(stdout);
        return 1;
    }
    fflush(stdout);
    return 0;
}

int commands_on_message(uint32_t type, const void *buf, uint32_t len)
{
    switch (type) {
    case MSG_S_SUBMIT_ACK: on_submit_ack(buf, len);   return 1;
    case MSG_S_REPLY:      show_reply(buf, len);      logs_active = 0; return 1;
    case MSG_S_NODES:      show_nodes(buf, len);      return 1;
    case MSG_S_STATUS:     show_status(buf, len);     return 1;
    case MSG_S_CRONS:      show_crons(buf, len);      return 1;
    case MSG_S_LOG_DATA:   return show_log_data(buf, len);
    default:
        ui_async_begin();
        printf("[Client] Ignoring unexpected message type %u.\n", type);
        return 0;
    }
}

/* ---------- misc ---------- */

static cmd_result_t cmd_help(session_t *s, int argc, char **argv)
{
    (void)s; (void)argc; (void)argv;
    puts("Commands:\n"
         "  nodes\n"
         "  submit <binary> -cores <n> -ram <MB> -time <sec> -prio <1-3> [-gpu <n>]\n"
         "         [-depends-on <id|g<group>,...>] [-group <id>] [-preemptible] [-every <sec>]\n"
         "  status <job_id>\n"
         "  logs <job_id> [-f]       (Ctrl+C stops following)\n"
         "  cancel <job_id>\n"
         "  migrate <job_id>\n"
         "  crons\n"
         "  cancel-cron <template_id>\n"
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
    { "help",        cmd_help        },
    { "exit",        cmd_exit        },
    { "quit",        cmd_exit        },
    { "nodes",       cmd_nodes       },
    { "submit",      cmd_submit      },
    { "status",      cmd_status      },
    { "logs",        cmd_logs        },
    { "cancel",      cmd_cancel      },
    { "migrate",     cmd_migrate     },
    { "crons",       cmd_crons       },
    { "cancel-cron", cmd_cancel_cron },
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
        return CMD_DONE;                    /* empty line */

    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        if (strcmp(argv[0], table[i].name) == 0)
            return table[i].fn(s, argc, argv);

    printf("[Client] Unknown command '%s'. Type 'help'.\n", argv[0]);
    return CMD_DONE;
}
