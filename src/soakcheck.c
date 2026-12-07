#include "soakcheck.h"

#include "monitor.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void sc_params_default(sc_params *p)
{
    *p = (sc_params){.min_duration_s = 1200, .horizon_h = 48};
}

const char *sc_level_name(sc_level l)
{
    static const char *const n[] = {"PASS", "INFO", "WARN", "FAIL"};
    return l <= SC_FAIL ? n[l] : "?";
}

static void add(sc_report *r, const char *name, sc_level l, const char *fmt, ...)
{
    if (r->n == SC_MAX_CHECKS)
        return;
    sc_check *c = &r->c[r->n++];
    c->name = name;
    c->level = l;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->detail, sizeof c->detail, fmt, ap);
    va_end(ap);
    if (l == SC_FAIL)
        r->fails++;
    else if (l == SC_WARN)
        r->warns++;
}

/* ---------- log line helpers ---------- */

int sc_field(const char *line, const char *key, char *buf, size_t n)
{
    size_t kl = strlen(key);
    const char *end = line + strcspn(line, "\n");
    for (const char *p = line; (p = strstr(p, key)) && p < end; p++) {
        if (p == line || p[-1] != ' ' || p[kl] != '=')
            continue;
        const char *v = p + kl + 1;
        size_t len = 0;
        if (*v == '"') {
            for (v++; v < end && *v != '"'; v++) {
                if (*v == '\\' && v + 1 < end)
                    v++;
                if (len + 1 < n)
                    buf[len++] = *v;
            }
        } else {
            for (; v < end && *v != ' '; v++)
                if (len + 1 < n)
                    buf[len++] = *v;
        }
        buf[len] = '\0';
        return 0;
    }
    return -1;
}

static bool field_u64(const char *line, const char *key, uint64_t *out)
{
    char b[32];
    char *e;
    if (sc_field(line, key, b, sizeof b) != 0 || b[0] < '0' || b[0] > '9')
        return false;
    *out = strtoull(b, &e, 10);
    return *e == '\0';
}

static bool field_is(const char *line, const char *key, const char *val)
{
    char b[64];
    return sc_field(line, key, b, sizeof b) == 0 && strcmp(b, val) == 0;
}

static long long days_from_civil(long long y, unsigned m, unsigned d)
{
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long long)doe - 719468;
}

int sc_parse_iso(const char *s, double *t)
{
    int Y, M, D, h, mi;
    double sec;
    int used = 0;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%lf%n", &Y, &M, &D, &h, &mi, &sec, &used) != 6 ||
        s[used] != 'Z' || M < 1 || M > 12 || D < 1 || D > 31 || h > 23 || mi > 59 || sec >= 61)
        return -1;
    *t = (double)days_from_civil(Y, (unsigned)M, (unsigned)D) * 86400.0 + h * 3600.0 +
         mi * 60.0 + sec;
    return 0;
}

static bool line_event(const char *line, const char *event)
{
    return field_is(line, "event", event);
}

/* Iterates the lines of text: *line points at each start; returns false at the end. */
static bool next_line(const char **cur, const char **line)
{
    if (!*cur || !**cur)
        return false;
    *line = *cur;
    const char *nl = strchr(*cur, '\n');
    *cur = nl ? nl + 1 : *cur + strlen(*cur);
    return true;
}

/* ---------- log scan ---------- */

#define MAX_HB 20000
#define HOURLY_LIMIT_S 3601.0 /* "at least hourly" + 1 s of tick scheduling */
#define MAX_OPEN 32

typedef struct {
    unsigned startups, shutdowns;
    double   t_first_startup, t_last;
    const char *startup;  /* first startup line */
    const char *shutdown; /* last shutdown line */
    const char *last;     /* last non-empty line */
    double  *hb;          /* heartbeat times */
    size_t   n_hb;
    size_t   hb_incomplete;      /* heartbeats missing a required field */
    char     hb_missing[48];     /* the first missing field */
    double   t_shutdown;
    /* longest outages */
    double   max_sensor_down_s, max_degraded_s, t_degraded;
    /* disk */
    double   disk_t[2];
    uint64_t disk_mb[2], disk_min;
    size_t   n_disk;
    unsigned storage_low;
    /* faults */
    unsigned sensor_faults, sensor_recovered, process_exits, process_ups_after_exit;
    unsigned degraded, restored, hcsr04_faults, skipped;
    char     open_faults[MAX_OPEN][24]; /* sensor names with an unrecovered fault */
    size_t   n_open_faults;
    char     open_exits[MAX_OPEN][24];
    size_t   n_open_exits;
    bool     open_degraded;
} log_scan;

static void open_add(char set[][24], size_t *n, const char *name)
{
    for (size_t i = 0; i < *n; i++)
        if (strcmp(set[i], name) == 0)
            return;
    if (*n < MAX_OPEN)
        snprintf(set[(*n)++], 24, "%s", name);
}

static bool open_remove(char set[][24], size_t *n, const char *name)
{
    for (size_t i = 0; i < *n; i++)
        if (strcmp(set[i], name) == 0) {
            memmove(&set[i], &set[i + 1], (*n - i - 1) * sizeof set[0]);
            (*n)--;
            return true;
        }
    return false;
}

static void disk_point(log_scan *s, double t, const char *line)
{
    uint64_t mb;
    if (!field_u64(line, "disk_free_mb", &mb))
        return;
    if (s->n_disk == 0) {
        s->disk_t[0] = t;
        s->disk_mb[0] = mb;
        s->disk_min = mb;
    }
    s->disk_t[1] = t;
    s->disk_mb[1] = mb;
    if (mb < s->disk_min)
        s->disk_min = mb;
    s->n_disk++;
}

/* The graded heartbeat content: process liveness, RSS, cumulative counts.
 * Returns the first missing field, or NULL. */
static const char *hb_missing_field(const char *hb, const char *startup)
{
    char v[32];
    if (sc_field(hb, "total_motion_episodes", v, sizeof v) != 0)
        return "total_motion_episodes";
    if (sc_field(hb, "total_distance_readings", v, sizeof v) != 0)
        return "total_distance_readings";
    if (!field_is(hb, "proc_crop_guard", "up"))
        return "proc_crop_guard=up";
    if (sc_field(hb, "rss_kb_crop_guard", v, sizeof v) != 0)
        return "rss_kb_crop_guard";
    if (startup && field_is(startup, "arch", "multi")) {
        if (sc_field(hb, "proc_pir", v, sizeof v) != 0)
            return "proc_pir";
        if (!field_is(startup, "range", "off") && sc_field(hb, "proc_hcsr04", v, sizeof v) != 0)
            return "proc_hcsr04";
    }
    return NULL;
}

static void scan_log(const char *log, log_scan *s)
{
    memset(s, 0, sizeof *s);
    s->hb = malloc(MAX_HB * sizeof *s->hb);
    const char *cur = log, *line;
    while (next_line(&cur, &line)) {
        double t;
        if (sc_parse_iso(line, &t) != 0)
            continue;
        s->last = line;
        s->t_last = t;
        char name[24];
        if (line_event(line, "startup")) {
            if (s->startups++ == 0) {
                s->t_first_startup = t;
                s->startup = line;
            }
            disk_point(s, t, line);
        } else if (line_event(line, "shutdown")) {
            s->shutdowns++;
            s->shutdown = line;
            s->t_shutdown = t;
        } else if (line_event(line, "heartbeat")) {
            if (s->hb && s->n_hb < MAX_HB)
                s->hb[s->n_hb++] = t;
            disk_point(s, t, line);
            const char *miss = hb_missing_field(line, s->startup);
            if (miss && s->hb_incomplete++ == 0)
                snprintf(s->hb_missing, sizeof s->hb_missing, "%s", miss);
        } else if (line_event(line, "storage_low")) {
            s->storage_low++;
        } else if (line_event(line, "sensor_fault")) {
            s->sensor_faults++;
            if (sc_field(line, "sensor", name, sizeof name) == 0) {
                open_add(s->open_faults, &s->n_open_faults, name);
                if (strcmp(name, "hcsr04") == 0)
                    s->hcsr04_faults++;
            }
        } else if (line_event(line, "sensor_recovered")) {
            s->sensor_recovered++;
            char v[32];
            if (sc_field(line, "down_s", v, sizeof v) == 0 && atof(v) > s->max_sensor_down_s)
                s->max_sensor_down_s = atof(v);
            if (sc_field(line, "sensor", name, sizeof name) == 0)
                open_remove(s->open_faults, &s->n_open_faults, name);
        } else if (line_event(line, "process_exit")) {
            s->process_exits++;
            if (sc_field(line, "name", name, sizeof name) == 0)
                open_add(s->open_exits, &s->n_open_exits, name);
        } else if (line_event(line, "process_up")) {
            if (sc_field(line, "name", name, sizeof name) == 0 &&
                open_remove(s->open_exits, &s->n_open_exits, name))
                s->process_ups_after_exit++;
        } else if (line_event(line, "degraded")) {
            s->degraded++;
            if (!s->open_degraded)
                s->t_degraded = t;
            s->open_degraded = true;
        } else if (line_event(line, "restored")) {
            s->restored++;
            if (s->open_degraded && t - s->t_degraded > s->max_degraded_s)
                s->max_degraded_s = t - s->t_degraded;
            s->open_degraded = false;
        } else if (line_event(line, "investigation_skipped")) {
            s->skipped++;
        }
    }
}

/* ---------- resources ---------- */

#define MAX_PROCS 8

typedef struct {
    char     name[24];
    unsigned rows;
    double   t_prev, max_gap;
    bool     have_base;
    uint64_t base_rss, last_rss, max_rss;
    double   cpu_sum, cpu_max;
    unsigned cpu_n;
} proc_res;

static proc_res *proc_get(proc_res *p, size_t *n, const char *name)
{
    for (size_t i = 0; i < *n; i++)
        if (strcmp(p[i].name, name) == 0)
            return &p[i];
    if (*n == MAX_PROCS)
        return NULL;
    proc_res *q = &p[(*n)++];
    memset(q, 0, sizeof *q);
    snprintf(q->name, sizeof q->name, "%s", name);
    return q;
}

static void scan_resources(const char *csv, proc_res *p, size_t *n)
{
    *n = 0;
    const char *cur = csv, *line;
    while (next_line(&cur, &line)) {
        /* t_wall,process,pid,rss_kb,cpu_pct,cpu_s_total */
        char buf[256];
        size_t len = strcspn(line, "\n");
        if (len >= sizeof buf)
            continue;
        memcpy(buf, line, len);
        buf[len] = '\0';
        char *f[6];
        char *s = buf;
        int k = 0;
        for (; k < 6 && s; k++) {
            f[k] = s;
            char *c = strchr(s, ',');
            if (c)
                *c = '\0';
            s = c ? c + 1 : NULL;
        }
        double t;
        if (k < 6 || sc_parse_iso(f[0], &t) != 0)
            continue; /* header or torn */
        proc_res *q = proc_get(p, n, f[1]);
        if (!q)
            continue;
        if (q->rows++ && t - q->t_prev > q->max_gap)
            q->max_gap = t - q->t_prev;
        q->t_prev = t;
        uint64_t rss = strtoull(f[3], NULL, 10);
        if (rss > q->max_rss)
            q->max_rss = rss;
        if (f[4][0]) {
            /* cpu_pct is empty on a pid's first sample, which can be taken
             * before exec finished (small RSS): base the growth check on
             * later samples only. */
            double cpu = strtod(f[4], NULL);
            q->cpu_sum += cpu;
            q->cpu_n++;
            if (cpu > q->cpu_max)
                q->cpu_max = cpu;
            if (!q->have_base) {
                q->have_base = true;
                q->base_rss = rss;
            }
            q->last_rss = rss;
        }
    }
}

/* ---------- the checks ---------- */

static size_t count_rows(const char *csv)
{
    size_t n = 0;
    const char *cur = csv, *line;
    while (next_line(&cur, &line))
        if (line[0] >= '0' && line[0] <= '9')
            n++;
    return n;
}

void sc_run(const sc_params *p, const char *log, const char *events_csv,
            const char *resources_csv, const char *inv_csv, sc_report *r)
{
    memset(r, 0, sizeof *r);
    if (!log) {
        add(r, "log", SC_FAIL, "system log missing");
        return;
    }
    log_scan s;
    scan_log(log, &s);
    if (!s.startup) {
        add(r, "log", SC_FAIL, "no startup line in the system log");
        free(s.hb);
        return;
    }

    /* duration */
    double t_end = s.shutdown ? s.t_last : s.t_last;
    double dur = t_end - s.t_first_startup;
    {
        sc_level l = dur >= (double)p->min_duration_s ? SC_PASS : SC_FAIL;
        if (l == SC_PASS && s.startups > 1)
            l = SC_WARN;
        add(r, "duration", l, "%.0f s (need >= %llu s); %u startup line(s)%s", dur,
            (unsigned long long)p->min_duration_s, s.startups,
            s.startups > 1 ? ": crop_guard was restarted" : "");
    }

    /* shutdown */
    {
        char reason[32] = "";
        bool last_is_shutdown = s.last && line_event(s.last, "shutdown");
        if (last_is_shutdown)
            sc_field(s.last, "reason", reason, sizeof reason);
        bool orderly = strcmp(reason, "signal") == 0 || strcmp(reason, "duration") == 0;
        sc_level l = last_is_shutdown && orderly ? SC_PASS : SC_FAIL;
        if (l == SC_PASS && s.shutdowns < s.startups)
            l = SC_WARN;
        add(r, "shutdown", l, "%s%s%s; %u shutdown / %u startup line(s)",
            last_is_shutdown ? "last line is shutdown reason=" : "last line is not a shutdown line",
            reason, last_is_shutdown && !orderly ? " (not orderly)" : "", s.shutdowns,
            s.startups);
    }

    /* events */
    if (!events_csv) {
        add(r, "events", SC_FAIL, "sensor CSV missing");
    } else {
        mon_counts c = {0};
        const char *cur = events_csv, *line;
        while (next_line(&cur, &line))
            mon_count_sensor_line(&c, line);
        size_t rows = count_rows(events_csv);
        uint64_t store_err = 0, tm = 0, td = 0, tt = 0;
        bool have_err = s.shutdown && field_u64(s.shutdown, "run_store_errors", &store_err);
        const char *tot = s.shutdown ? s.shutdown : NULL;
        bool have_tot = tot && field_u64(tot, "total_motion_episodes", &tm) &&
                        field_u64(tot, "total_distance_readings", &td) &&
                        field_u64(tot, "total_threats", &tt);
        bool match = have_tot && tm == c.motion_episodes && td == c.distance_readings &&
                     tt == c.threats;
        sc_level l = SC_PASS;
        if (rows == 0 || (have_err && store_err > 0))
            l = SC_FAIL;
        else if (!have_tot || !match)
            l = SC_WARN;
        add(r, "events", l,
            "%zu rows (motion_episodes=%llu distance=%llu timeouts=%llu threats=%llu); "
            "store_errors=%s; log totals %s",
            rows, (unsigned long long)c.motion_episodes, (unsigned long long)c.distance_readings,
            (unsigned long long)c.range_timeouts, (unsigned long long)c.threats,
            have_err ? (store_err ? "NONZERO" : "0") : "unknown",
            !have_tot ? "unavailable" : match ? "match" : "DIFFER");
    }

    /* heartbeats */
    {
        uint64_t hb_s = p->heartbeat_s;
        if (!hb_s)
            field_u64(s.startup, "heartbeat_s", &hb_s);
        if (!hb_s) {
            add(r, "heartbeats", SC_FAIL, "heartbeat interval unknown");
        } else {
            double max_gap = 0;
            for (size_t i = 1; i < s.n_hb; i++)
                if (s.hb[i] - s.hb[i - 1] > max_gap)
                    max_gap = s.hb[i] - s.hb[i - 1];
            double first_gap = s.n_hb ? s.hb[0] - s.t_first_startup : dur;
            if (first_gap > max_gap)
                max_gap = first_gap;
            if (s.n_hb && s.shutdown && s.t_shutdown - s.hb[s.n_hb - 1] > max_gap)
                max_gap = s.t_shutdown - s.hb[s.n_hb - 1]; /* last heartbeat -> end */
            long expect = (long)(dur / (double)hb_s);
            bool enough = (long)s.n_hb >= expect - 1;
            /* "at least hourly" whatever the interval; 1 s for tick scheduling */
            double limit = (double)hb_s + 10.0;
            if (limit > HOURLY_LIMIT_S)
                limit = HOURLY_LIMIT_S;
            bool gaps_ok = max_gap <= limit;
            bool content_ok = s.hb_incomplete == 0;
            add(r, "heartbeats", enough && gaps_ok && content_ok ? SC_PASS : SC_FAIL,
                "%zu heartbeat(s), about %ld expected at %llu s; max gap %.1f s (limit %.0f s); "
                "liveness/RSS/counts %s%s%s",
                s.n_hb, expect, (unsigned long long)hb_s, max_gap, limit,
                content_ok ? "in every heartbeat" : "MISSING in ",
                content_ok ? "" : "some heartbeat(s): ", content_ok ? "" : s.hb_missing);
            if (!content_ok) {
                sc_check *c = &r->c[r->n - 1];
                size_t l = strlen(c->detail);
                snprintf(c->detail + l, sizeof c->detail - l, " (%zu of %zu)", s.hb_incomplete,
                         s.n_hb);
            }
        }
    }

    /* resources */
    if (!resources_csv) {
        add(r, "resources", SC_FAIL, "resources CSV missing");
    } else {
        proc_res pr[MAX_PROCS];
        size_t n;
        scan_resources(resources_csv, pr, &n);
        uint64_t res_s = p->resource_s;
        if (!res_s)
            field_u64(s.startup, "resource_s", &res_s);
        bool multi = field_is(s.startup, "arch", "multi");
        bool hc = !field_is(s.startup, "range", "off");
        const char *need[3] = {"crop_guard", multi ? "pir" : NULL, multi && hc ? "hcsr04" : NULL};
        sc_level l = SC_PASS;
        char detail[640] = "";
        size_t dl = 0;
        for (int i = 0; i < 3; i++) {
            if (!need[i])
                continue;
            proc_res *q = NULL;
            for (size_t j = 0; j < n; j++)
                if (strcmp(pr[j].name, need[i]) == 0)
                    q = &pr[j];
            if (!q || q->rows == 0) {
                l = SC_FAIL;
                dl += (size_t)snprintf(detail + dl, sizeof detail - dl, "%s: no rows; ", need[i]);
                continue;
            }
            /* crop_guard is sampled on schedule; a child that was down at a
             * sample time misses that one. */
            double limit = (double)res_s * (i == 0 ? 1 : 2) + 10.0;
            bool gap_bad = res_s && q->rows > 1 && q->max_gap > limit;
            bool grew = q->have_base && q->last_rss > q->base_rss + 1024 &&
                        (double)q->last_rss > 1.2 * (double)q->base_rss;
            if (gap_bad && i == 0)
                l = SC_FAIL;
            else if ((gap_bad || grew) && l == SC_PASS)
                l = SC_WARN;
            if (dl < sizeof detail)
                dl += (size_t)snprintf(
                    detail + dl, sizeof detail - dl,
                    "%s: %u rows, max gap %.0f s%s, rss %llu->%llu kB (max %llu)%s, "
                    "cpu mean %.2f%% max %.2f%%; ",
                    q->name, q->rows, q->max_gap, gap_bad ? " (TOO LONG)" : "",
                    (unsigned long long)q->base_rss, (unsigned long long)q->last_rss,
                    (unsigned long long)q->max_rss, grew ? " GREW" : "",
                    q->cpu_n ? q->cpu_sum / q->cpu_n : 0.0, q->cpu_max);
            if (dl >= sizeof detail)
                dl = sizeof detail - 1;
        }
        if (dl >= 2 && detail[dl - 2] == ';')
            detail[dl - 2] = '\0';
        add(r, "resources", l, "%s", detail);
    }

    /* faults: a disconnected/killed sensor was exercised and recovered */
    {
        unsigned exercised = s.sensor_faults + s.process_exits;
        bool open = s.n_open_faults || s.n_open_exits || s.open_degraded;
        char end_faults[64] = "none";
        if (s.shutdown)
            sc_field(s.shutdown, "faults", end_faults, sizeof end_faults);
        sc_level l = exercised == 0 || open ? SC_FAIL : SC_PASS;
        if (l == SC_PASS && strcmp(end_faults, "none") != 0)
            l = SC_WARN;
        char openlist[256] = "";
        size_t ol = 0;
        for (size_t i = 0; i < s.n_open_faults && ol < sizeof openlist; i++)
            ol += (size_t)snprintf(openlist + ol, sizeof openlist - ol, " fault:%s",
                                   s.open_faults[i]);
        for (size_t i = 0; i < s.n_open_exits && ol < sizeof openlist; i++)
            ol += (size_t)snprintf(openlist + ol, sizeof openlist - ol, " process:%s",
                                   s.open_exits[i]);
        if (s.open_degraded && ol < sizeof openlist)
            snprintf(openlist + ol, sizeof openlist - ol, " degraded");
        add(r, "faults", l,
            "%u sensor_fault (%u hcsr04) / %u recovered; %u process_exit / %u back up; "
            "%u degraded / %u restored; faults at shutdown: %s%s%s",
            s.sensor_faults, s.hcsr04_faults, s.sensor_recovered, s.process_exits,
            s.process_ups_after_exit, s.degraded, s.restored, end_faults,
            exercised == 0 ? "; NO FAULT WAS EXERCISED" : "",
            open ? "; NOT RECOVERED:" : "");
        if (open) {
            sc_check *c = &r->c[r->n - 1];
            size_t cl = strlen(c->detail);
            snprintf(c->detail + cl, sizeof c->detail - cl, "%s", openlist);
        }
    }

    /* how long the longest injected outage lasted (the brief suggests a
     * 10-minute unplug; a kill -9 also meets the requirement) */
    if (s.sensor_faults + s.process_exits > 0)
        add(r, "fault_length", SC_INFO,
            "longest degraded period %.1f s; longest sensor fault %.1f s%s", s.max_degraded_s,
            s.max_sensor_down_s,
            s.max_degraded_s < 600.0 ? " (under 10 min; fine if a kill -9 was the injected fault)"
                                     : "");

    /* storage */
    {
        uint64_t floor_mb = 0;
        field_u64(s.startup, "min_free_mb", &floor_mb);
        if (s.n_disk < 2) {
            add(r, "storage", SC_FAIL, "need >= 2 disk_free_mb values (startup + heartbeats); got %zu",
                s.n_disk);
        } else {
            double hours = (s.disk_t[1] - s.disk_t[0]) / 3600.0;
            double used = (double)s.disk_mb[0] - (double)s.disk_mb[1];
            double rate = hours > 0 && used > 0 ? used / hours : 0;
            double proj = rate * p->horizon_h;
            double left = (double)s.disk_mb[1] - proj;
            sc_level l = s.storage_low ? SC_FAIL : left >= (double)floor_mb ? SC_PASS : SC_FAIL;
            add(r, "storage", l,
                "free %llu -> %llu MiB (min %llu) over %.2f h: %.1f MiB/h -> %.0f MiB in %.0f h, "
                "%.0f MiB left (floor %llu); %u storage_low",
                (unsigned long long)s.disk_mb[0], (unsigned long long)s.disk_mb[1],
                (unsigned long long)s.disk_min, hours, rate, proj, p->horizon_h, left,
                (unsigned long long)floor_mb, s.storage_low);
        }
    }

    /* investigations */
    {
        mon_counts c = {0};
        const char *cur = inv_csv, *line;
        while (next_line(&cur, &line))
            mon_count_inv_line(&c, line);
        add(r, "investigations", c.investigations ? SC_INFO : SC_WARN,
            "%llu (ok %llu, failed %llu; bird %llu, no_bird %llu, unknown %llu); %u skipped "
            "for storage%s",
            (unsigned long long)c.investigations, (unsigned long long)c.inv_ok,
            (unsigned long long)c.inv_failed, (unsigned long long)c.bird,
            (unsigned long long)c.no_bird, (unsigned long long)c.unknown, s.skipped,
            inv_csv ? "" : " (no results CSV)");
    }
    free(s.hb);
}
