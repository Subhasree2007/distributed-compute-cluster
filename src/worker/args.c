#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "worker.h"

/* whole string must be a number within [lo, hi] */
static int parse_long(const char *s, long lo, long hi, long *out)
{
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end != '\0' || v < lo || v > hi) return -1;
    *out = v;
    return 0;
}

int parse_args(int argc, char **argv, worker_cfg_t *c)
{
    int i = 1;
    long v;
    memset(c, 0, sizeof *c);
    c->discovery_port = DEFAULT_PORT_DISC;

    int have_cores = 0, have_ram = 0;

    if (argc > 1 && argv[1][0] != '-') {             /* optional fallback ip + port */
        if (argc < 3 || parse_long(argv[2], 1, 65535, &v) < 0) {
            fprintf(stderr, "Invalid fallback scheduler port.\n");
            return -1;
        }
        snprintf(c->sched_ip, sizeof c->sched_ip, "%s", argv[1]);
        c->sched_port = (int)v;
        c->has_fallback = 1;
        i = 3;
    }

    for (; i < argc; i++) {
        if (i + 1 >= argc) {
            fprintf(stderr, "Missing value for %s\n", argv[i]);
            return -1;
        }
        const char *val = argv[i + 1];
        if (!strcmp(argv[i], "-cores")) {
            if (parse_long(val, 1, INT_MAX, &v) < 0) goto bad;
            c->cores = (int)v; have_cores = 1;
        } else if (!strcmp(argv[i], "-ram")) {
            if (parse_long(val, 1, 1L << 30, &v) < 0) goto bad;
            c->ram_mb = v; have_ram = 1;
        } else if (!strcmp(argv[i], "-gpu")) {
            if (parse_long(val, 0, INT_MAX, &v) < 0) goto bad;
            c->gpu = (int)v;
        } else if (!strcmp(argv[i], "-discovery-port")) {
            if (parse_long(val, 1, 65535, &v) < 0) goto bad;
            c->discovery_port = (int)v;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return -1;
        }
        i++;                                          /* skip the value */
        continue;
    bad:
        fprintf(stderr, "Invalid value '%s' for %s\n", val, argv[i]);
        return -1;
    }

    if (!have_cores || !have_ram) {
        fprintf(stderr, "-cores and -ram are required.\n");
        return -1;
    }
    return 0;
}