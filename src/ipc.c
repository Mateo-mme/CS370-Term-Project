#include "ipc.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fit(int k, size_t n)
{
    return (k < 0 || (size_t)k >= n) ? -1 : k;
}

int ipc_format_hello(char *dst, size_t n, const char *sensor, long pid)
{
    return fit(snprintf(dst, n, "hello %s pid=%ld\n", sensor, pid), n);
}

int ipc_format_event(char *dst, size_t n, const event_record *r)
{
    switch (r->kind) {
    case EV_MOTION_START:
    case EV_MOTION_END:
        return fit(snprintf(dst, n, "ev %s t=%" PRIu64 " lat=%" PRId64 "\n",
                            r->kind == EV_MOTION_START ? "motion_start" : "motion_end",
                            r->t_mono_ns, r->latency_ns),
                   n);
    case EV_DISTANCE:
        return fit(snprintf(dst, n, "ev distance t=%" PRIu64 " lat=%" PRId64 " cm=%.6f ok=%d\n",
                            r->t_mono_ns, r->latency_ns, r->distance_cm, r->echo_ok ? 1 : 0),
                   n);
    case EV_THREAT:
        break; /* fusion happens in the parent */
    }
    return -1;
}

int ipc_format_heartbeat(char *dst, size_t n, uint64_t t_ns, uint64_t events)
{
    return fit(snprintf(dst, n, "hb t=%" PRIu64 " events=%" PRIu64 "\n", t_ns, events), n);
}

int ipc_format_err(char *dst, size_t n, const char *reason, const char *text)
{
    /* Keep it one line: newlines in text become spaces. */
    char clean[160];
    snprintf(clean, sizeof clean, "%s", text ? text : "");
    for (char *p = clean; *p; p++)
        if (*p == '\n' || *p == '\r')
            *p = ' ';
    return fit(snprintf(dst, n, "err %s %s\n", reason, clean), n);
}

int ipc_format_range(char *dst, size_t n, bool on)
{
    return fit(snprintf(dst, n, "range %s\n", on ? "on" : "off"), n);
}

/* Finds " key=" in s and parses its unsigned/signed/double value. */
static const char *find_key(const char *s, const char *key)
{
    size_t kl = strlen(key);
    for (const char *p = s; (p = strstr(p, key)); p++)
        if ((p == s || p[-1] == ' ') && p[kl] == '=')
            return p + kl + 1;
    return NULL;
}

static bool get_u64(const char *s, const char *key, uint64_t *out)
{
    const char *v = find_key(s, key);
    if (!v || *v < '0' || *v > '9')
        return false;
    char *end;
    errno = 0;
    unsigned long long x = strtoull(v, &end, 10);
    if (errno || (*end != ' ' && *end != '\0'))
        return false;
    *out = x;
    return true;
}

static bool get_i64(const char *s, const char *key, int64_t *out)
{
    const char *v = find_key(s, key);
    if (!v)
        return false;
    char *end;
    errno = 0;
    long long x = strtoll(v, &end, 10);
    if (errno || end == v || (*end != ' ' && *end != '\0'))
        return false;
    *out = x;
    return true;
}

static bool get_dbl(const char *s, const char *key, double *out)
{
    const char *v = find_key(s, key);
    if (!v)
        return false;
    char *end;
    errno = 0;
    double x = strtod(v, &end);
    if (errno || end == v || (*end != ' ' && *end != '\0'))
        return false;
    *out = x;
    return true;
}

/* Copies the word starting at s into dst; returns a pointer after it. */
static const char *word(const char *s, char *dst, size_t n)
{
    size_t len = strcspn(s, " ");
    if (len >= n)
        len = n - 1;
    memcpy(dst, s, len);
    dst[len] = '\0';
    s += strcspn(s, " ");
    return *s == ' ' ? s + 1 : s;
}

ipc_type ipc_parse(const char *line_in, ipc_msg *m)
{
    memset(m, 0, sizeof *m);
    char line[IPC_LINE_MAX + 1];
    size_t len = strcspn(line_in, "\r\n");
    if (len > IPC_LINE_MAX)
        return m->type = IPC_BAD;
    memcpy(line, line_in, len);
    line[len] = '\0';

    char cmd[16];
    const char *rest = word(line, cmd, sizeof cmd);
    if (strcmp(cmd, "hello") == 0) {
        rest = word(rest, m->sensor, sizeof m->sensor);
        int64_t pid;
        if (!m->sensor[0] || !get_i64(rest, "pid", &pid) || pid <= 0)
            return m->type = IPC_BAD;
        m->pid = (long)pid;
        return m->type = IPC_HELLO;
    }
    if (strcmp(cmd, "ev") == 0) {
        char kind[16];
        rest = word(rest, kind, sizeof kind);
        event_record *r = &m->ev;
        if (!get_u64(rest, "t", &r->t_mono_ns) || !get_i64(rest, "lat", &r->latency_ns))
            return m->type = IPC_BAD;
        if (strcmp(kind, "motion_start") == 0) {
            r->kind = EV_MOTION_START;
        } else if (strcmp(kind, "motion_end") == 0) {
            r->kind = EV_MOTION_END;
        } else if (strcmp(kind, "distance") == 0) {
            uint64_t ok;
            r->kind = EV_DISTANCE;
            if (!get_dbl(rest, "cm", &r->distance_cm) || !get_u64(rest, "ok", &ok) || ok > 1)
                return m->type = IPC_BAD;
            r->echo_ok = (int)ok;
        } else {
            return m->type = IPC_BAD;
        }
        return m->type = IPC_EVENT;
    }
    if (strcmp(cmd, "hb") == 0) {
        if (!get_u64(rest, "t", &m->t_ns) || !get_u64(rest, "events", &m->events))
            return m->type = IPC_BAD;
        return m->type = IPC_HEARTBEAT;
    }
    if (strcmp(cmd, "err") == 0) {
        rest = word(rest, m->reason, sizeof m->reason);
        if (!m->reason[0])
            return m->type = IPC_BAD;
        snprintf(m->text, sizeof m->text, "%s", rest);
        return m->type = IPC_ERR;
    }
    if (strcmp(cmd, "range") == 0) {
        if (strcmp(rest, "on") == 0)
            m->range_on = true;
        else if (strcmp(rest, "off") != 0)
            return m->type = IPC_BAD;
        return m->type = IPC_RANGE;
    }
    return m->type = IPC_BAD;
}

/* ---------- line reader ---------- */

void ipc_reader_init(ipc_reader *r)
{
    memset(r, 0, sizeof *r);
}

void ipc_reader_feed(ipc_reader *r, const char *data, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = data[i];
        if (r->discarding) {
            if (c == '\n')
                r->discarding = false; /* the dropped line ends here */
            continue;
        }
        if (r->len == sizeof r->buf) {
            /* The caller is not taking lines: drop the incomplete one. */
            r->dropped++;
            r->len -= r->cur;
            r->cur = 0;
            r->discarding = c != '\n';
            continue;
        }
        r->buf[r->len++] = c;
        if (c == '\n') {
            r->cur = 0;
        } else if (++r->cur > IPC_LINE_MAX) {
            r->dropped++;
            r->len -= r->cur;
            r->cur = 0;
            r->discarding = true;
        }
    }
}

bool ipc_reader_next(ipc_reader *r, char *out, size_t cap)
{
    char *nl = memchr(r->buf, '\n', r->len);
    if (!nl)
        return false;
    size_t len = (size_t)(nl - r->buf);
    size_t copy = len < cap - 1 ? len : cap - 1;
    memcpy(out, r->buf, copy);
    out[copy] = '\0';
    memmove(r->buf, nl + 1, r->len - len - 1);
    r->len -= len + 1;
    return true;
}
