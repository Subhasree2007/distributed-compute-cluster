#ifndef OSN_LOG_H
#define OSN_LOG_H
/* Prints "[HH:MM:SS] [<component>] <msg>" to stdout. Thread-safe. */
void log_line(const char *component, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
#endif