/* /proc parsers and the resource CSV (slice 3). */
#include "../test_util.h"
#include "procstat.h"

#include <string.h>

static void test_parsers(void)
{
    uint64_t t = 0, rss = 0;
    /* Real line from this Pi (cat): utime=0 stime=0. */
    const char *cat = "12975 (cat) R 12968 12975 12968 0 -1 4194304 146 0 1 0 0 0 0 0 20 0 1 0 "
                      "505381 5709824 355 18446744073709551615\n";
    CHECK(ps_parse_stat_ticks(cat, &t) == 0 && t == 0);
    /* utime=123, stime=45; a command name with spaces and ')'. */
    const char *odd = "7 (a) b) c) S 1 7 7 0 -1 4194560 10 0 0 0 123 45 0 0 20 0 1 0 99 1000 50\n";
    CHECK(ps_parse_stat_ticks(odd, &t) == 0 && t == 168);
    CHECK(ps_parse_stat_ticks("7 (x S 1", &t) == -1);         /* no ')' */
    CHECK(ps_parse_stat_ticks("7 (x) S 1 2 3", &t) == -1);   /* too short */
    CHECK(ps_parse_stat_ticks("7 (x) S 1 7 7 0 -1 4 10 0 0 0 abc 45 0", &t) == -1);

    const char *status = "Name:\tcrop_guard\nVmPeak:\t   2000 kB\nVmRSS:\t    1604 kB\nThreads:\t1\n";
    CHECK(ps_parse_rss_kb(status, &rss) == 0 && rss == 1604);
    CHECK(ps_parse_rss_kb("Name:\tx\n", &rss) == -1); /* kernel threads have no VmRSS */
    CHECK(ps_parse_rss_kb("XVmRSS:\t5 kB\n", &rss) == -1);
    CHECK(ps_parse_rss_kb("VmRSS:\t kB\n", &rss) == -1);

    CHECK_NEAR(ps_cpu_pct(50, 100, 1000000000ULL), 50.0, 1e-9);   /* 0.5 s of 1 s */
    CHECK_NEAR(ps_cpu_pct(1, 100, 2000000000ULL), 0.5, 1e-9);
    CHECK_NEAR(ps_cpu_pct(200, 100, 1000000000ULL), 200.0, 1e-9); /* two CPUs busy */
    CHECK(ps_cpu_pct(5, 100, 0) == 0.0 && ps_cpu_pct(5, 0, 1) == 0.0);
}

static void test_read_self(void)
{
    uint64_t t, rss;
    CHECK(ps_read(getpid(), &t, &rss) == 0);
    CHECK(rss > 0 && rss < 1024 * 1024);
    CHECK(ps_read(0x7ffffff0, &t, &rss) == -1); /* no such process */
}

static void test_resmon(void)
{
    char path[128];
    CHECK(make_temp_file(path, sizeof path, "resources") == 0);
    resmon m;
    const uint64_t s = 1000000000ULL;
    CHECK(resmon_open(&m, path, 60 * s, 100 * s) == 0);
    resmon_track(&m, "self", getpid());
    resmon_track(&m, "gone", 0x7ffffff0);
    struct timespec w = {1796659200, 0};

    CHECK(resmon_poll(&m, 100 * s, w, false) == 1); /* "gone" is skipped */
    CHECK(m.p[0].sampled && !m.p[1].sampled);
    CHECK(resmon_poll(&m, 159 * s, w, false) == 0);  /* not yet */
    volatile double x = 0;
    for (int i = 0; i < 20000000; i++) /* some CPU time */
        x += i * 0.5;
    CHECK(resmon_poll(&m, 160 * s, w, false) == 1);
    CHECK(m.p[0].cpu_pct >= 0.0 && m.p[0].peak_rss_kb >= m.p[0].rss_kb);
    CHECK(resmon_poll(&m, 161 * s, w, true) == 1);   /* forced */

    /* Untracking keeps the entry (peaks) but stops sampling. */
    resmon_untrack(&m, "self");
    CHECK(resmon_poll(&m, 300 * s, w, true) == 0);
    CHECK(m.p[0].peak_rss_kb > 0 && !m.p[0].sampled);
    /* Tracking a name again with a new pid starts a new CPU baseline. */
    resmon_track(&m, "self", getpid());
    CHECK(m.n == 2 && !m.p[0].have_last);
    CHECK(m.rows == 3 && m.write_errors == 0);
    resmon_close(&m);

    char *csv = read_file(path);
    CHECK(csv && strncmp(csv, RESMON_HEADER, strlen(RESMON_HEADER)) == 0);
    char first[96];
    snprintf(first, sizeof first, "\n2026-12-07T16:00:00.000000Z,self,%ld,", (long)getpid());
    CHECK(csv && strstr(csv, first));
    /* First sample of a pid: empty cpu_pct. Later ones have a value. */
    int empty_cpu = 0, lines = 0;
    for (const char *p = csv; p && (p = strchr(p, '\n')) && p[1]; p++) {
        lines++;
        /* t,process,pid,rss,cpu,total: count fields 5 empty */
        const char *q = p + 1;
        for (int f = 0; f < 4 && q; f++)
            q = strchr(q, ',') ? strchr(q, ',') + 1 : NULL;
        if (q && *q == ',')
            empty_cpu++;
    }
    CHECK(lines == 3 && empty_cpu == 1);
    free(csv);

    /* Reopening an existing file does not repeat the header. */
    CHECK(resmon_open(&m, path, s, 0) == 0);
    resmon_close(&m);
    csv = read_file(path);
    int headers = 0;
    for (const char *p = csv; p && (p = strstr(p, "t_wall,process")); p++)
        headers++;
    CHECK(headers == 1);
    free(csv);
    unlink(path);
}

int main(void)
{
    test_parsers();
    test_read_self();
    test_resmon();
    TEST_DONE("test_procstat");
}
