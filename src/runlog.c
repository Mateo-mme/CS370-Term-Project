#include "runlog.h"

#include "csv.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Room kept free for " truncated=1\n" and the NUL. */
#define RESERVE 16

int runlog_open(runlog *l, const char *path)
{
    *l = (runlog){.fd = -1};
    int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    l->fd = fd;
    return 0;
}

void runlog_close(runlog *l)
{
    if (l->fd >= 0)
        close(l->fd);
    l->fd = -1;
}

/* Appends s (n bytes) if it fits; otherwise marks the line truncated. */
static bool put(runlog_line *ln, const char *s, size_t n)
{
    if (ln->truncated || ln->len + n + RESERVE > sizeof ln->buf) {
        ln->truncated = true;
        return false;
    }
    memcpy(ln->buf + ln->len, s, n);
    ln->len += n;
    ln->buf[ln->len] = '\0';
    return true;
}

void runlog_begin(runlog_line *ln, struct timespec wall, const char *level, const char *event)
{
    ln->len = 0;
    ln->truncated = false;
    ln->buf[0] = '\0';
    ln->level = strcmp(level, "error") == 0 ? 2 : strcmp(level, "warn") == 0 ? 1 : 0;
    char ts[48];
    if (csv_format_wall_time(ts, sizeof ts, wall) < 0)
        snprintf(ts, sizeof ts, "?");
    put(ln, ts, strlen(ts));
    runlog_str(ln, "level", level);
    runlog_str(ln, "event", event);
}

static bool needs_quotes(const char *v)
{
    if (!*v)
        return true;
    for (const unsigned char *p = (const unsigned char *)v; *p; p++)
        if (*p <= ' ' || *p == '"' || *p == '=' || *p == '\\' || *p == 0x7f)
            return true;
    return false;
}

void runlog_str(runlog_line *ln, const char *key, const char *val)
{
    if (!val)
        val = "";
    /* Build the whole field first, so a field is either complete or absent. */
    char field[RUNLOG_LINE_MAX];
    size_t n = 0, cap = sizeof field - 1;
    int k = snprintf(field, sizeof field, " %s=", key);
    if (k < 0 || (size_t)k >= cap) {
        ln->truncated = true;
        return;
    }
    n = (size_t)k;
    bool q = needs_quotes(val);
    if (q)
        field[n++] = '"';
    for (const unsigned char *p = (const unsigned char *)val; *p; p++) {
        char esc[8];
        size_t e;
        if (q && (*p == '"' || *p == '\\')) {
            esc[0] = '\\';
            esc[1] = (char)*p;
            e = 2;
        } else if (*p == '\n') {
            memcpy(esc, "\\n", 2);
            e = 2;
        } else if (*p == '\r') {
            memcpy(esc, "\\r", 2);
            e = 2;
        } else if (*p == '\t') {
            memcpy(esc, "\\t", 2);
            e = 2;
        } else if (*p < ' ' || *p == 0x7f) {
            snprintf(esc, sizeof esc, "\\x%02x", *p);
            e = 4;
        } else {
            esc[0] = (char)*p;
            e = 1;
        }
        if (n + e + 2 > cap) {
            ln->truncated = true;
            return;
        }
        memcpy(field + n, esc, e);
        n += e;
    }
    if (q)
        field[n++] = '"';
    put(ln, field, n);
}

void runlog_u64(runlog_line *ln, const char *key, uint64_t val)
{
    char v[24];
    snprintf(v, sizeof v, "%" PRIu64, val);
    runlog_str(ln, key, v);
}

void runlog_i64(runlog_line *ln, const char *key, int64_t val)
{
    char v[24];
    snprintf(v, sizeof v, "%" PRId64, val);
    runlog_str(ln, key, v);
}

void runlog_dbl(runlog_line *ln, const char *key, double val, int decimals)
{
    char v[48];
    snprintf(v, sizeof v, "%.*f", decimals, val);
    runlog_str(ln, key, v);
}

const char *runlog_finish(runlog_line *ln)
{
    if (ln->truncated) {
        memcpy(ln->buf + ln->len, " truncated=1", 12);
        ln->len += 12;
        ln->truncated = false; /* only once */
    }
    ln->buf[ln->len++] = '\n';
    ln->buf[ln->len] = '\0';
    return ln->buf;
}

int runlog_commit(runlog *l, runlog_line *ln)
{
    runlog_finish(ln);
    if (ln->level > 0 || l->mirror_all)
        fprintf(stderr, "crop_guard: %s", ln->buf);
    if (l->fd < 0) {
        l->write_errors++;
        return -1;
    }
    const char *s = ln->buf;
    size_t n = ln->len;
    while (n) {
        ssize_t w = write(l->fd, s, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            l->write_errors++;
            return -1;
        }
        s += w;
        n -= (size_t)w;
    }
    if (fsync(l->fd) != 0) {
        l->write_errors++;
        return -1;
    }
    l->lines++;
    return 0;
}
