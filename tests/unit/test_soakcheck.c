/* Soak-run checker rules (slice 4) on generated fixture files. */
#include "../test_util.h"
#include "soakcheck.h"

#include <stdarg.h>
#include <stdbool.h>
#include <string.h>

/* 2026-12-07T16:00:00Z + s seconds */
static void iso(char *b, size_t n, double s)
{
    int sec = (int)s;
    snprintf(b, n, "2026-12-07T%02d:%02d:%02d.%06dZ", 16 + sec / 3600, sec / 60 % 60, sec % 60,
             (int)((s - sec) * 1e6));
}

typedef struct {
    char  *buf;
    size_t len, cap;
} sb;

static void put(sb *s, const char *fmt, ...)
{
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (s->len + (size_t)k + 1 > s->cap) {
        s->cap = (s->len + (size_t)k + 1) * 2;
        s->buf = realloc(s->buf, s->cap);
    }
    memcpy(s->buf + s->len, tmp, (size_t)k + 1);
    s->len += (size_t)k;
}

static void log_add(sb *s, double t, const char *rest)
{
    char b[40];
    iso(b, sizeof b, t);
    put(s, "%s %s\n", b, rest);
}

/* What can be broken in the fixture. */
typedef struct {
    double   duration;       /* 1250 */
    int      skip_hb;        /* heartbeat number to leave out (0 = none) */
    bool     no_shutdown;
    const char *reason;      /* "signal" */
    bool     no_fault;
    bool     unrecovered;    /* hcsr04 fault never recovered */
    bool     exit_no_up;     /* pir process exit without process_up */
    bool     store_errors;
    bool     rss_growth;
    bool     no_hcsr04_rows;
    bool     two_startups;
    bool     storage_low;
    uint64_t disk_drop_mb;   /* total drop over the run (default 10) */
    bool     totals_differ;
    int      hb_every;       /* heartbeat interval, s (default 120) */
    int      hb_drop;        /* heartbeat number whose field is left out */
    const char *hb_drop_key; /* which: "proc_hcsr04", "rss_kb_crop_guard", ... */
} fx;

typedef struct {
    sb log, ev, res, inv;
} files;

static void build(const fx *o, files *f)
{
    memset(f, 0, sizeof *f);
    double D = o->duration;
    uint64_t disk0 = 20000, drop = o->disk_drop_mb;
    int every = o->hb_every ? o->hb_every : 120;
    char su[256];
    snprintf(su, sizeof su,
             "level=info event=startup pid=1 arch=multi mode=irq backend=processes "
             "resource_s=60 data_dir=data disk_free_mb=20000 min_free_mb=1024 "
             "range=motion heartbeat_s=%d", every);
    log_add(&f->log, 0, su);
    if (o->two_startups)
        log_add(&f->log, 30, "level=info event=startup pid=2 arch=multi heartbeat_s=120 resource_s=60");
    if (!o->no_fault) {
        log_add(&f->log, 300, "level=warn event=process_exit name=pir pid=5 reason=signal:9");
        log_add(&f->log, 300.1, "level=warn event=degraded mode=distance_only pir=down hcsr04=up");
        if (!o->exit_no_up) {
            log_add(&f->log, 301.2, "level=info event=process_up name=pir pid=7 restarts=1");
            log_add(&f->log, 301.3, "level=info event=restored mode=both pir=up hcsr04=up");
        }
        log_add(&f->log, 660, "level=warn event=sensor_fault sensor=hcsr04 reason=no_echo readings=10");
        log_add(&f->log, 660.1, "level=warn event=degraded mode=motion_only pir=up hcsr04=fault");
        if (!o->unrecovered) {
            log_add(&f->log, 720, "level=info event=sensor_recovered sensor=hcsr04 down_s=60.0");
            log_add(&f->log, 720.1, "level=info event=restored mode=both pir=up hcsr04=up");
        }
    }
    if (o->storage_low)
        log_add(&f->log, 800, "level=warn event=storage_low target=disk reason=low_free_space");
    int n_hb = (int)(D / every);
    for (int i = 1; i <= n_hb; i++) {
        if (i == o->skip_hb)
            continue;
        static const char *const keys[] = {"proc_crop_guard", "proc_pir", "proc_hcsr04",
                                           "rss_kb_crop_guard", "total_motion_episodes"};
        static const char *const vals[] = {"up", "up", "up", "1600", "1"};
        char rest[512];
        int k = snprintf(rest, sizeof rest,
                         "level=info event=heartbeat seq=%d uptime_s=%d faults=none "
                         "disk_free_mb=%llu", i, i * every,
                         (unsigned long long)(disk0 - drop * (uint64_t)i / (uint64_t)n_hb));
        for (size_t j = 0; j < sizeof keys / sizeof keys[0]; j++)
            if (!(i == o->hb_drop && o->hb_drop_key && strcmp(o->hb_drop_key, keys[j]) == 0))
                k += snprintf(rest + k, sizeof rest - (size_t)k, " %s=%s", keys[j], vals[j]);
        snprintf(rest + k, sizeof rest - (size_t)k, " total_distance_readings=3");
        log_add(&f->log, (double)i * every, rest);
    }
    if (!o->no_shutdown) {
        char rest[512];
        snprintf(rest, sizeof rest,
                 "level=info event=shutdown reason=%s uptime_s=%d faults=%s run_events=5 "
                 "run_store_errors=%d total_motion_episodes=%d total_distance_readings=3 "
                 "total_threats=1",
                 o->reason, (int)D, o->unrecovered ? "hcsr04" : "none", o->store_errors ? 2 : 0,
                 o->totals_differ ? 9 : 1);
        log_add(&f->log, D, rest);
    }

    put(&f->ev, "t_mono_ns,t_wall_iso,mode,event,distance_cm,echo_ok,latency_ns\n");
    put(&f->ev, "1000,2026-12-07T16:01:00.000000Z,irq,motion_start,,,50000\n");
    put(&f->ev, "2000,2026-12-07T16:01:00.100000Z,irq,distance,18.20,1,20000\n");
    put(&f->ev, "2000,2026-12-07T16:01:00.100000Z,irq,threat,18.20,1,20000\n");
    put(&f->ev, "3000,2026-12-07T16:01:00.200000Z,irq,distance,18.30,1,20000\n");
    put(&f->ev, "4000,2026-12-07T16:01:00.300000Z,irq,distance,,0,20000\n");

    put(&f->res, "t_wall,process,pid,rss_kb,cpu_pct,cpu_s_total\n");
    const char *procs[] = {"crop_guard", "pir", "hcsr04"};
    for (int k = 0; k * 60 <= D; k++) {
        char t[40];
        iso(t, sizeof t, k * 60.0);
        for (int p = 0; p < 3; p++) {
            if (p == 2 && o->no_hcsr04_rows)
                continue;
            unsigned rss = p == 0 ? 1600 : 1500;
            if (p == 0 && o->rss_growth)
                rss += (unsigned)k * 200;
            if (k == 0)
                put(&f->res, "%s,%s,%d,%u,,0.00\n", t, procs[p], 10 + p, p == 0 ? rss : 320u);
            else
                put(&f->res, "%s,%s,%d,%u,0.%d00,0.0%d\n", t, procs[p], 10 + p, rss, p + 1, k);
        }
    }

    put(&f->inv, "event_id,inv_id,t_motion_ns,t_trigger_ns,t_trigger_wall,distance_cm,"
                 "close_readings,spawn_latency_ms,total_ms,status,worker_exit,verdict,rule,"
                 "n_frames,n_fg_frames,mean_fg_frac,max_fg_frac,video,frames_dir,log\n");
    put(&f->inv, "1,inv_a,1,2,2026-12-07T16:01:00.000000Z,18.20,2,1.0,8000,ok,0,bird,r,6,6,"
                 "0.08,0.09,v.h264,,l.log\n");
}

static void run(const fx *o, sc_report *r)
{
    files f;
    build(o, &f);
    sc_params p;
    sc_params_default(&p);
    sc_run(&p, f.log.buf, f.ev.buf, f.res.buf, f.inv.buf, r);
    free(f.log.buf);
    free(f.ev.buf);
    free(f.res.buf);
    free(f.inv.buf);
}

static sc_level level_of(const sc_report *r, const char *name)
{
    for (size_t i = 0; i < r->n; i++)
        if (strcmp(r->c[i].name, name) == 0)
            return r->c[i].level;
    return (sc_level)-1;
}

static const char *detail_of(const sc_report *r, const char *name)
{
    for (size_t i = 0; i < r->n; i++)
        if (strcmp(r->c[i].name, name) == 0)
            return r->c[i].detail;
    return "";
}

static fx good(void)
{
    return (fx){.duration = 1250, .reason = "signal", .disk_drop_mb = 10};
}

static void test_helpers(void)
{
    char b[64];
    const char *line = "2026-12-07T16:00:00.000000Z level=info event=x a=1 video=\"d/a b.h264\" "
                       "ab=2 empty=\"\"";
    CHECK(sc_field(line, "a", b, sizeof b) == 0 && strcmp(b, "1") == 0);
    CHECK(sc_field(line, "ab", b, sizeof b) == 0 && strcmp(b, "2") == 0);
    CHECK(sc_field(line, "video", b, sizeof b) == 0 && strcmp(b, "d/a b.h264") == 0);
    CHECK(sc_field(line, "empty", b, sizeof b) == 0 && b[0] == '\0');
    CHECK(sc_field(line, "b", b, sizeof b) == -1);
    CHECK(sc_field("x=1\ny=2", "y", b, sizeof b) == -1); /* one line only */
    double t;
    CHECK(sc_parse_iso("1970-01-01T00:00:00.000000Z", &t) == 0 && t == 0);
    CHECK(sc_parse_iso("2026-12-07T16:00:00.000000Z", &t) == 0 && t == 1796659200.0);
    CHECK(sc_parse_iso("2024-02-29T00:00:01.5Z", &t) == 0 && t == 1709164801.5);
    CHECK(sc_parse_iso("2026-13-07T16:00:00Z", &t) == -1);
    CHECK(sc_parse_iso("2026-12-07 16:00:00Z", &t) == -1);
    CHECK(sc_parse_iso("t_wall,process", &t) == -1);
}

static void test_good_run(void)
{
    sc_report r;
    fx o = good();
    run(&o, &r);
    CHECK(r.fails == 0 && r.warns == 0);
    for (size_t i = 0; i < r.n; i++)
        if (r.c[i].level >= SC_WARN)
            fprintf(stderr, "unexpected %s %s: %s\n", sc_level_name(r.c[i].level), r.c[i].name,
                    r.c[i].detail);
    CHECK(level_of(&r, "investigations") == SC_INFO);
    CHECK(strstr(detail_of(&r, "events"), "5 rows") && strstr(detail_of(&r, "events"), "match"));
    CHECK(strstr(detail_of(&r, "faults"), "1 process_exit / 1 back up"));
    CHECK(strstr(detail_of(&r, "heartbeats"), "10 heartbeat(s)") &&
          strstr(detail_of(&r, "heartbeats"), "limit 130 s") &&
          strstr(detail_of(&r, "heartbeats"), "in every heartbeat"));
    CHECK(level_of(&r, "fault_length") == SC_INFO &&
          strstr(detail_of(&r, "fault_length"), "degraded period 60.0 s") &&
          strstr(detail_of(&r, "fault_length"), "sensor fault 60.0 s (under 10 min"));
    /* The 320 kB first sample (before exec) does not count as growth. */
    CHECK(strstr(detail_of(&r, "resources"), "pir: 21 rows") &&
          !strstr(detail_of(&r, "resources"), "GREW"));
}

static void test_failing_runs(void)
{
    sc_report r;
    fx o;

    o = good(), o.duration = 1100;
    run(&o, &r);
    CHECK(level_of(&r, "duration") == SC_FAIL);

    o = good(), o.two_startups = true;
    run(&o, &r);
    CHECK(level_of(&r, "duration") == SC_WARN && level_of(&r, "shutdown") == SC_WARN);

    o = good(), o.no_shutdown = true;
    run(&o, &r);
    CHECK(level_of(&r, "shutdown") == SC_FAIL && r.fails >= 1);

    o = good(), o.reason = "error";
    run(&o, &r);
    CHECK(level_of(&r, "shutdown") == SC_FAIL);

    o = good(), o.skip_hb = 5;
    run(&o, &r);
    CHECK(level_of(&r, "heartbeats") == SC_FAIL); /* 240 s gap */

    o = good(), o.no_fault = true;
    run(&o, &r);
    CHECK(level_of(&r, "faults") == SC_FAIL && strstr(detail_of(&r, "faults"), "NO FAULT"));

    o = good(), o.unrecovered = true;
    run(&o, &r);
    CHECK(level_of(&r, "faults") == SC_FAIL &&
          strstr(detail_of(&r, "faults"), "NOT RECOVERED: fault:hcsr04 degraded"));

    o = good(), o.exit_no_up = true;
    run(&o, &r);
    CHECK(level_of(&r, "faults") == SC_FAIL && strstr(detail_of(&r, "faults"), "process:pir"));

    o = good(), o.store_errors = true;
    run(&o, &r);
    CHECK(level_of(&r, "events") == SC_FAIL);

    o = good(), o.totals_differ = true;
    run(&o, &r);
    CHECK(level_of(&r, "events") == SC_WARN && strstr(detail_of(&r, "events"), "DIFFER"));

    o = good(), o.rss_growth = true;
    run(&o, &r);
    CHECK(level_of(&r, "resources") == SC_WARN && strstr(detail_of(&r, "resources"), "GREW"));

    o = good(), o.no_hcsr04_rows = true;
    run(&o, &r);
    CHECK(level_of(&r, "resources") == SC_FAIL);

    o = good(), o.storage_low = true;
    run(&o, &r);
    CHECK(level_of(&r, "storage") == SC_FAIL);

    /* 10 000 MiB used in ~0.33 h -> 48 h would need far more than is left. */
    o = good(), o.disk_drop_mb = 10000;
    run(&o, &r);
    CHECK(level_of(&r, "storage") == SC_FAIL);
}

/* The graded heartbeat: liveness, RSS and counts in every heartbeat, and a
 * gap of at most an hour whatever --heartbeat-s says. */
static void test_heartbeat_rules(void)
{
    sc_report r;
    fx o;
    static const char *const keys[] = {"proc_crop_guard", "proc_pir", "proc_hcsr04",
                                       "rss_kb_crop_guard", "total_motion_episodes"};
    for (size_t j = 0; j < sizeof keys / sizeof keys[0]; j++) {
        o = good(), o.hb_drop = 7, o.hb_drop_key = keys[j];
        run(&o, &r);
        CHECK(level_of(&r, "heartbeats") == SC_FAIL &&
              strstr(detail_of(&r, "heartbeats"), keys[j]) &&
              strstr(detail_of(&r, "heartbeats"), "(1 of 10)"));
    }
    /* 30-minute heartbeats over 8000 s: fine (last one -> shutdown 800 s). */
    o = good(), o.duration = 8000, o.hb_every = 1800;
    run(&o, &r);
    CHECK(level_of(&r, "heartbeats") == SC_PASS &&
          strstr(detail_of(&r, "heartbeats"), "max gap 1800.0 s (limit 1810 s)"));
    /* Configured every 3700 s: over an hour, so FAIL even though on schedule. */
    o = good(), o.duration = 8000, o.hb_every = 3700;
    run(&o, &r);
    CHECK(level_of(&r, "heartbeats") == SC_FAIL &&
          strstr(detail_of(&r, "heartbeats"), "max gap 3700.0 s (limit 3601 s)"));
    /* Last heartbeat long before the shutdown line counts as a gap. */
    o = good(), o.duration = 1250, o.skip_hb = 10;
    run(&o, &r);
    CHECK(level_of(&r, "heartbeats") == SC_FAIL); /* 1080 -> 1250 = 170 s > 130 */
}

static void test_missing_files(void)
{
    sc_report r;
    sc_params p;
    sc_params_default(&p);
    sc_run(&p, NULL, NULL, NULL, NULL, &r);
    CHECK(r.fails == 1 && r.n == 1);
    sc_run(&p, "garbage\n", NULL, NULL, NULL, &r);
    CHECK(r.fails == 1 && strstr(r.c[0].detail, "no startup"));
    files f;
    fx o = good();
    build(&o, &f);
    sc_run(&p, f.log.buf, NULL, NULL, NULL, &r);
    CHECK(level_of(&r, "events") == SC_FAIL && level_of(&r, "resources") == SC_FAIL &&
          level_of(&r, "investigations") == SC_WARN);
    free(f.log.buf);
    free(f.ev.buf);
    free(f.res.buf);
    free(f.inv.buf);
}

int main(void)
{
    test_heartbeat_rules();
    test_helpers();
    test_good_run();
    test_failing_runs();
    test_missing_files();
    TEST_DONE("test_soakcheck");
}
