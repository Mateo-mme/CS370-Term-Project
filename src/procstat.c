#include "procstat.h"

#include "csv.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int ps_parse_stat_ticks(const char *text, uint64_t *ticks)
{
    /* "pid (comm) state ppid ... utime stime ...": comm may contain ") ",
     * so start after the last ')'. Then state is field 3; utime is 14. */
    const char *p = strrchr(text, ')');
    if (!p)
        return -1;
    p++;
    uint64_t ut = 0, st = 0;
    for (int field = 3; field <= 15; field++) {
        while (*p == ' ')
            p++;
        if (!*p || *p == '\n')
            return -1;
        if (field == 14 || field == 15) {
            char *end;
            errno = 0;
            unsigned long long v = strtoull(p, &end, 10);
            if (errno || end == p)
                return -1;
            if (field == 14)
                ut = v;
            else
                st = v;
            p = end;
        } else {
            p += strcspn(p, " \n");
        }
    }
    *ticks = ut + st;
    return 0;
}

int ps_parse_rss_kb(const char *text, uint64_t *rss_kb)
{
    const char *p = strstr(text, "VmRSS:");
    if (!p || (p != text && p[-1] != '\n'))
        return -1;
    p += 6;
    char *end;
    errno = 0;
    unsigned long long v = strtoull(p, &end, 10);
    if (errno || end == p)
        return -1;
    *rss_kb = v;
    return 0;
}

double ps_cpu_pct(uint64_t d_ticks, long hz, uint64_t d_wall_ns)
{
    if (hz <= 0 || d_wall_ns == 0)
        return 0.0;
    return 100.0 * ((double)d_ticks / (double)hz) / ((double)d_wall_ns / 1e9);
}

static int read_small(const char *path, char *buf, size_t cap)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t len = 0;
    for (;;) {
        ssize_t r = read(fd, buf + len, cap - 1 - len);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        len += (size_t)r;
        if (len == cap - 1)
            break;
    }
    close(fd);
    buf[len] = '\0';
    return len ? 0 : -1;
}

int ps_read(pid_t pid, uint64_t *ticks, uint64_t *rss_kb)
{
    char path[64], buf[4096];
    snprintf(path, sizeof path, "/proc/%ld/stat", (long)pid);
    if (read_small(path, buf, sizeof buf) < 0 || ps_parse_stat_ticks(buf, ticks) < 0)
        return -1;
    snprintf(path, sizeof path, "/proc/%ld/status", (long)pid);
    if (read_small(path, buf, sizeof buf) < 0 || ps_parse_rss_kb(buf, rss_kb) < 0)
        return -1;
    return 0;
}

/* ---------- resmon ---------- */

int resmon_open(resmon *m, const char *path, uint64_t interval_ns, uint64_t now_ns)
{
    *m = (resmon){.fd = -1, .interval_ns = interval_ns, .next_ns = now_ns};
    m->hz = sysconf(_SC_CLK_TCK);
    int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) == 0 && st.st_size == 0) {
        ssize_t w = write(fd, RESMON_HEADER, strlen(RESMON_HEADER));
        if (w != (ssize_t)strlen(RESMON_HEADER) || fsync(fd) != 0) {
            int e = errno;
            close(fd);
            errno = e;
            return -1;
        }
    }
    m->fd = fd;
    return 0;
}

void resmon_close(resmon *m)
{
    if (m->fd >= 0)
        close(m->fd);
    m->fd = -1;
}

static ps_proc *find(resmon *m, const char *name)
{
    for (size_t i = 0; i < m->n; i++)
        if (strcmp(m->p[i].name, name) == 0)
            return &m->p[i];
    return NULL;
}

void resmon_track(resmon *m, const char *name, pid_t pid)
{
    ps_proc *p = find(m, name);
    if (!p) {
        if (m->n == RESMON_MAX)
            return;
        p = &m->p[m->n++];
        *p = (ps_proc){0};
        snprintf(p->name, sizeof p->name, "%s", name);
    }
    if (p->pid != pid) {
        p->pid = pid;
        p->have_last = false; /* new process: new CPU baseline */
        p->sampled = false;
    }
}

void resmon_untrack(resmon *m, const char *name)
{
    ps_proc *p = find(m, name);
    if (!p)
        return;
    p->pid = 0; /* keep the entry (and its peaks) for the heartbeat */
    p->have_last = false;
    p->sampled = false;
}

int resmon_poll(resmon *m, uint64_t now_ns, struct timespec wall, bool force)
{
    if (!force && now_ns < m->next_ns)
        return 0;
    m->next_ns = now_ns + m->interval_ns;
    char ts[48];
    csv_format_wall_time(ts, sizeof ts, wall);
    int rows = 0;
    for (size_t i = 0; i < m->n; i++) {
        ps_proc *p = &m->p[i];
        if (p->pid <= 0)
            continue;
        uint64_t ticks, rss;
        if (ps_read(p->pid, &ticks, &rss) < 0) {
            p->sampled = false;
            continue;
        }
        char cpu[32] = "";
        if (p->have_last && now_ns > p->last_ns && ticks >= p->last_ticks) {
            p->cpu_pct = ps_cpu_pct(ticks - p->last_ticks, m->hz, now_ns - p->last_ns);
            if (p->cpu_pct > p->peak_cpu_pct)
                p->peak_cpu_pct = p->cpu_pct;
            snprintf(cpu, sizeof cpu, "%.3f", p->cpu_pct);
        }
        p->have_last = true;
        p->last_ticks = ticks;
        p->last_ns = now_ns;
        p->rss_kb = rss;
        if (rss > p->peak_rss_kb)
            p->peak_rss_kb = rss;
        p->cpu_s_total = m->hz > 0 ? (double)ticks / (double)m->hz : 0;
        p->sampled = true;
        if (m->fd < 0)
            continue;
        char row[160];
        int k = snprintf(row, sizeof row, "%s,%s,%ld,%" PRIu64 ",%s,%.2f\n", ts, p->name,
                         (long)p->pid, rss, cpu, p->cpu_s_total);
        if (k < 0 || (size_t)k >= sizeof row || write(m->fd, row, (size_t)k) != k ||
            fsync(m->fd) != 0) {
            m->write_errors++;
            continue;
        }
        m->rows++;
        rows++;
    }
    return rows;
}
