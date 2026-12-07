/* System log (slice 2): one append-only text file of key=value lines, e.g.
 *
 *   2026-12-07T17:30:00.123456Z level=info event=heartbeat uptime_s=3600 motion_episodes=12
 *
 * Each line is built in memory, then written with a single write() and
 * fsync()ed, so a crash or power loss loses at most the line in flight (the
 * same guarantee as csv_store). warn/error lines are also printed to stderr.
 * Named runlog, not syslog, so it cannot shadow <syslog.h> under -Isrc. */
#ifndef RUNLOG_H
#define RUNLOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

#define RUNLOG_LINE_MAX 4096

typedef struct {
    int      fd;            /* -1: closed (lines are then only mirrored to stderr) */
    bool     mirror_all;    /* also print info lines to stderr */
    uint64_t lines, write_errors;
} runlog;

/* One line being built. Values that are empty or contain a space, '"', '=',
 * '\\' or a control character are double-quoted, with '"' and '\\' escaped
 * and control characters written as \n, \r, \t or \xHH. If the line would
 * exceed RUNLOG_LINE_MAX, later fields are dropped and "truncated=1" is
 * appended. */
typedef struct {
    char   buf[RUNLOG_LINE_MAX];
    size_t len;
    bool   truncated;
    int    level; /* 0 info, 1 warn, 2 error */
} runlog_line;

/* Opens (creating) path for appending. Returns 0, or -1 with errno set. */
int runlog_open(runlog *l, const char *path);
void runlog_close(runlog *l);

/* level: "info", "warn" or "error". */
void runlog_begin(runlog_line *ln, struct timespec wall, const char *level, const char *event);
void runlog_str(runlog_line *ln, const char *key, const char *val);
void runlog_u64(runlog_line *ln, const char *key, uint64_t val);
void runlog_i64(runlog_line *ln, const char *key, int64_t val);
void runlog_dbl(runlog_line *ln, const char *key, double val, int decimals);
/* Terminates the line (adds truncated=1 and '\n') and returns it. */
const char *runlog_finish(runlog_line *ln);
/* runlog_finish, then write + fsync (and stderr for warn/error). Returns 0 or -1. */
int runlog_commit(runlog *l, runlog_line *ln);

#endif
