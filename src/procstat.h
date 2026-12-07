/* Per-process CPU and resident memory from /proc (slice 3).
 *
 * resmon samples a small set of named processes (crop_guard itself, the
 * sensor processes, a running camera worker) every interval and appends one
 * row per process to a CSV:
 *   t_wall,process,pid,rss_kb,cpu_pct,cpu_s_total
 * cpu_pct is the share of one CPU used since the previous sample of the same
 * pid (empty on a pid's first sample); cpu_s_total is utime+stime so far. */
#ifndef PROCSTAT_H
#define PROCSTAT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#define RESMON_HEADER "t_wall,process,pid,rss_kb,cpu_pct,cpu_s_total\n"
#define RESMON_MAX 8

/* Pure parsers. Return 0, or -1 if the text is not in the expected format. */
/* /proc/<pid>/stat: utime + stime in clock ticks (fields 14 and 15; the
 * command name in field 2 may contain spaces and parentheses). */
int ps_parse_stat_ticks(const char *text, uint64_t *ticks);
/* /proc/<pid>/status: the VmRSS line, in kB. */
int ps_parse_rss_kb(const char *text, uint64_t *rss_kb);
/* CPU share (%) of one CPU: d_ticks over d_wall_ns at hz ticks per second. */
double ps_cpu_pct(uint64_t d_ticks, long hz, uint64_t d_wall_ns);

/* Reads both files for pid. Returns 0, or -1 (e.g. the process is gone). */
int ps_read(pid_t pid, uint64_t *ticks, uint64_t *rss_kb);

typedef struct {
    char     name[24];
    pid_t    pid;
    bool     have_last;
    uint64_t last_ticks, last_ns;
    uint64_t rss_kb, peak_rss_kb;
    double   cpu_pct, peak_cpu_pct;
    double   cpu_s_total;
    bool     sampled; /* the last sample succeeded */
} ps_proc;

typedef struct {
    int      fd;
    long     hz;
    ps_proc  p[RESMON_MAX];
    size_t   n;
    uint64_t interval_ns, next_ns;
    uint64_t rows, write_errors;
} resmon;

/* Opens (creating, header if empty) the CSV. Returns 0, or -1 with errno. */
int resmon_open(resmon *m, const char *path, uint64_t interval_ns, uint64_t now_ns);
void resmon_close(resmon *m);
/* Starts or updates tracking of name; a new pid resets its CPU baseline
 * (the peak values are kept, they describe the name over the whole run). */
void resmon_track(resmon *m, const char *name, pid_t pid);
void resmon_untrack(resmon *m, const char *name);
/* If now_ns has reached the next sample time (or force), samples every
 * tracked process and appends its row. Returns the number of rows written. */
int resmon_poll(resmon *m, uint64_t now_ns, struct timespec wall, bool force);

#endif
