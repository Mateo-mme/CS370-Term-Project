/* Software-only: cumulative counts, fault/recovery detection and heartbeat
 * (monitor.c), with a fake clock and a temporary log file. */
#include "../test_util.h"
#include "monitor.h"

#include <string.h>

#define MS 1000000ULL
#define S  1000000000ULL

static uint64_t fake_now;
static uint64_t clk_now(void *ctx)
{
    (void)ctx;
    return fake_now;
}
static int clk_sleep(void *ctx, uint64_t t)
{
    (void)ctx;
    fake_now = t;
    return 0;
}
static void clk_wall(void *ctx, struct timespec *ts)
{
    (void)ctx;
    ts->tv_sec = 1796659200 + (time_t)(fake_now / S);
    ts->tv_nsec = (long)(fake_now % S);
}
static const mono_clock CLK = {clk_now, clk_sleep, clk_wall, NULL};

typedef struct {
    char    path[128];
    runlog  log;
    monitor m;
} fixture;

static void setup(fixture *f, const mon_params *p, const mon_counts *restored)
{
    fake_now = 0;
    CHECK(make_temp_file(f->path, sizeof f->path, "monitor") == 0);
    CHECK(runlog_open(&f->log, f->path) == 0);
    mon_params d;
    mon_params_default(&d);
    mon_init(&f->m, p ? p : &d, &f->log, &CLK, restored, 0);
}

/* Returns the log so far (caller frees). */
static char *contents(fixture *f)
{
    return read_file(f->path);
}

static int count(const char *s, const char *needle)
{
    int n = 0;
    for (const char *p = s; p && (p = strstr(p, needle)); p += strlen(needle))
        n++;
    return n;
}

static void teardown(fixture *f)
{
    runlog_close(&f->log);
    unlink(f->path);
}

static event_record ev(event_kind k, uint64_t t, double cm, int ok)
{
    return (event_record){.t_mono_ns = t, .kind = k, .distance_cm = cm, .echo_ok = ok};
}

static void feed(fixture *f, event_record r)
{
    fake_now = r.t_mono_ns;
    mon_on_event(&f->m, &r);
}

static void test_defaults(void)
{
    mon_params p;
    mon_params_default(&p);
    CHECK(p.fault_echoes == 10 && p.pir_stuck_ns == 600 * S && p.camera_fails == 2 &&
          p.heartbeat_ns == 3600 * S);
    CHECK(p.disk_dir == NULL && p.min_free_mb == 1024 && p.disk_check_ns == 10 * S);
}

static void test_hcsr04_fault(void)
{
    fixture f;
    setup(&f, NULL, NULL);
    feed(&f, ev(EV_MOTION_START, 0, 0, 0));
    for (int i = 0; i < 9; i++) /* N-1: no fault yet */
        feed(&f, ev(EV_DISTANCE, (uint64_t)(i + 1) * 100 * MS, -1, 0));
    char *s = contents(&f);
    CHECK(s && count(s, "sensor_fault") == 0);
    free(s);
    feed(&f, ev(EV_DISTANCE, 1000 * MS, -1, 0)); /* 10th */
    for (int i = 0; i < 20; i++)                 /* no repeats while active */
        feed(&f, ev(EV_DISTANCE, (1100 + (uint64_t)i * 100) * MS, 410, 0));
    feed(&f, ev(EV_DISTANCE, 5000 * MS, 18.2, 1));
    feed(&f, ev(EV_DISTANCE, 5100 * MS, 18.2, 1));
    s = contents(&f);
    CHECK(s && count(s, "event=sensor_fault sensor=hcsr04 reason=no_echo readings=10") == 1);
    CHECK(s && count(s, "event=sensor_recovered sensor=hcsr04 down_s=4.0") == 1);
    CHECK(s && count(s, "level=warn") == 1);
    free(s);
    CHECK(f.m.total.distance_readings == 32 && f.m.total.range_timeouts == 10 &&
          f.m.total.faults == 1);
    /* A valid echo in between resets the run. */
    for (int i = 0; i < 9; i++)
        feed(&f, ev(EV_DISTANCE, (6000 + (uint64_t)i * 100) * MS, -1, 0));
    feed(&f, ev(EV_DISTANCE, 7000 * MS, 18.2, 1));
    for (int i = 0; i < 9; i++)
        feed(&f, ev(EV_DISTANCE, (8000 + (uint64_t)i * 100) * MS, -1, 0));
    s = contents(&f);
    CHECK(s && count(s, "sensor_fault") == 1);
    free(s);
    teardown(&f);
}

static void test_pir_stuck(void)
{
    mon_params p;
    mon_params_default(&p);
    p.pir_stuck_ns = 10 * S;
    fixture f;
    setup(&f, &p, NULL);
    feed(&f, ev(EV_MOTION_START, 1 * S, 0, 0));
    fake_now = 10 * S;
    mon_on_tick(&f.m, fake_now);
    char *s = contents(&f);
    CHECK(s && count(s, "sensor_fault") == 0);
    free(s);
    fake_now = 11 * S;
    mon_on_tick(&f.m, fake_now);
    mon_on_tick(&f.m, 12 * S);
    feed(&f, ev(EV_MOTION_END, 20 * S, 0, 0));
    s = contents(&f);
    CHECK(s && count(s, "event=sensor_fault sensor=pir reason=stuck_high held_s=10") == 1);
    CHECK(s && count(s, "event=sensor_recovered sensor=pir down_s=9.0") == 1);
    free(s);
    /* Normal short episodes never fault. */
    for (int i = 0; i < 50; i++) {
        feed(&f, ev(EV_MOTION_START, (30 + (uint64_t)i * 6) * S, 0, 0));
        mon_on_tick(&f.m, (31 + (uint64_t)i * 6) * S);
        feed(&f, ev(EV_MOTION_END, (31 + (uint64_t)i * 6) * S + 150 * MS, 0, 0));
    }
    s = contents(&f);
    CHECK(s && count(s, "sensor_fault") == 1);
    free(s);
    CHECK(f.m.total.motion_episodes == 51);
    teardown(&f);
}

static inv_row row(uint64_t id, const char *status, const char *verdict)
{
    inv_row r = {.event_id = id, .inv_id = "inv_x", .status = status,
                 .trig = {.distance_cm = 18.29}, .total_ms = 8602};
    snprintf(r.w.verdict, sizeof r.w.verdict, "%s", verdict);
    if (*verdict)
        snprintf(r.w.video, sizeof r.w.video, "data/video/cam 1.h264");
    return r;
}

static void test_camera_and_investigation_line(void)
{
    fixture f;
    setup(&f, NULL, NULL);
    inv_row r = row(12, "ok", "bird");
    mon_on_investigation(&f.m, &r, true);
    char *s = contents(&f);
    CHECK(s && count(s, "level=info event=investigation event_id=12 inv_id=inv_x trigger=both pir=1 "
                        "distance_cm=18.29 classification=bird video=\"data/video/cam 1.h264\" "
                        "status=ok total_ms=8602 stored=yes\n") == 1);
    free(s);
    r = row(13, "camera_error", "");
    mon_on_investigation(&f.m, &r, true);
    r = row(14, "interrupted", ""); /* Ctrl-C: not a camera failure, does not reset */
    mon_on_investigation(&f.m, &r, true);
    s = contents(&f);
    CHECK(s && count(s, "sensor_fault") == 0);
    CHECK(s && count(s, "level=warn event=investigation event_id=13") == 1);
    CHECK(s && count(s, "classification=none video=none status=camera_error") == 1);
    free(s);
    r = row(15, "timeout", "");
    mon_on_investigation(&f.m, &r, true);
    r = row(16, "spawn_error", "");
    mon_on_investigation(&f.m, &r, true);
    r = row(17, "ok", "no_bird");
    mon_on_investigation(&f.m, &r, true);
    s = contents(&f);
    CHECK(s && count(s, "event=sensor_fault sensor=camera reason=timeout failed_runs=2") == 1);
    CHECK(s && count(s, "event=sensor_recovered sensor=camera") == 1);
    free(s);
    mon_counts c = f.m.total;
    CHECK(c.investigations == 6 && c.inv_ok == 2 && c.inv_failed == 4 && c.bird == 1 &&
          c.no_bird == 1 && c.unknown == 0 && c.faults == 1);
    /* A results row that could not be stored: storage fault, then recovery. */
    r = row(18, "ok", "bird");
    mon_on_investigation(&f.m, &r, false);
    mon_on_investigation(&f.m, &r, true);
    s = contents(&f);
    CHECK(s && count(s, "event=storage_error target=storage reason=results_csv_write") == 1);
    CHECK(s && count(s, "stored=no") == 1);
    CHECK(s && count(s, "event=storage_recovered target=storage") == 1);
    free(s);
    teardown(&f);
}

static void test_storage_watcher(void)
{
    fixture f;
    setup(&f, NULL, NULL);
    mon_on_store_stats(&f.m, 5, 0, 1 * S);
    mon_on_store_stats(&f.m, 5, 2, 2 * S); /* two rows failed */
    mon_on_store_stats(&f.m, 5, 3, 3 * S); /* still failing: no repeat */
    mon_on_store_stats(&f.m, 6, 3, 4 * S); /* a row stored: recovered */
    mon_on_store_stats(&f.m, 7, 3, 5 * S);
    char *s = contents(&f);
    CHECK(s && count(s, "event=storage_error target=storage reason=sensor_csv_write failed_rows=2") == 1);
    CHECK(s && count(s, "storage_error") == 1);
    CHECK(s && count(s, "event=storage_recovered target=storage down_s=2.0") == 1);
    free(s);
    teardown(&f);
}

static void test_heartbeat(void)
{
    mon_params p;
    mon_params_default(&p);
    p.heartbeat_ns = 60 * S;
    mon_counts restored = {.motion_episodes = 7, .investigations = 3, .bird = 2};
    fixture f;
    setup(&f, &p, &restored);
    /* Tick every 100 ms for 10 virtual minutes, with a motion episode at 30 s. */
    for (uint64_t t = 100 * MS; t <= 600 * S; t += 100 * MS) {
        fake_now = t;
        if (t == 30 * S)
            feed(&f, ev(EV_MOTION_START, t, 0, 0));
        mon_on_tick(&f.m, t);
    }
    char *s = contents(&f);
    CHECK(s && count(s, "event=heartbeat") == 10);
    CHECK(s && count(s, "event=heartbeat seq=1 uptime_s=60 faults=none last_event_age_s=30.0 "
                        "new_motion_episodes=1 ") == 1);
    CHECK(s && count(s, "seq=2 uptime_s=120 faults=none last_event_age_s=90.0 new_motion_episodes=0 ") == 1);
    CHECK(s && count(s, "total_motion_episodes=8 ") == 10);
    CHECK(s && count(s, "total_investigations=3 total_inv_ok=0 total_inv_failed=0 total_bird=2 ") == 10);
    free(s);
    /* A long gap (e.g. a stall) gives one heartbeat, not a burst. */
    fake_now = 4000 * S;
    mon_on_tick(&f.m, fake_now);
    mon_on_tick(&f.m, fake_now + 1);
    s = contents(&f);
    CHECK(s && count(s, "event=heartbeat") == 11);
    free(s);
    /* No events at all yet: age is "none". */
    fixture g;
    setup(&g, &p, NULL);
    mon_on_tick(&g.m, 60 * S);
    s = contents(&g);
    CHECK(s && count(s, "last_event_age_s=none") == 1);
    free(s);
    teardown(&g);
    teardown(&f);
}

static void test_restore_counts(void)
{
    mon_counts c = {0};
    const char *sensor[] = {
        "t_mono_ns,t_wall_iso,mode,event,distance_cm,echo_ok,latency_ns\n",
        "1,2026-12-07T15:42:51.842000Z,irq,motion_start,,,1\n",
        "2,2026-12-07T15:42:51.854000Z,irq,distance,18.19,1,2\n",
        "3,2026-12-07T15:42:51.854000Z,irq,threat,18.19,1,2\n",
        "4,2026-12-07T15:42:51.954000Z,irq,distance,,0,\n",
        "5,2026-12-07T15:42:52.054000Z,irq,distance,410.00,0,9\n",
        "6,2026-12-07T15:42:53.011000Z,irq,motion_end,,,1\n",
        "7,2026-12-07T15:4",          /* torn last line */
        "garbage\n",
    };
    for (size_t i = 0; i < sizeof sensor / sizeof sensor[0]; i++)
        mon_count_sensor_line(&c, sensor[i]);
    CHECK(c.motion_episodes == 1 && c.distance_readings == 3 && c.range_timeouts == 1 &&
          c.threats == 1);

    const char *inv[] = {
        INV_CSV_HEADER,
        "1,inv_a,1,2,2026-12-07T15:42:51.949846Z,18.29,2,17.9,13210.7,ok,0,bird,"
        "sauvola_fg>=0.04@50%,6,6,0.0821,0.0854,\"data/video/a,b.h264\",data/frames/x,log\n",
        "2,inv_b,1,2,2026-12-07T15:45:32.001000Z,20.81,2,8.4,8494.4,ok,0,no_bird,r,6,0,0.0060,"
        "0.0060,v,f,l\n",
        "3,inv_c,1,2,2026-12-07T15:46:00.000000Z,20.00,2,,0.5,spawn_error,,,,,,,,,,\n",
        "4,inv_d,1,2,2026-12-07T15:47:00.000000Z,20.00,2,1.0,9.0,ok,0,unknown,r,1,0,0,0,v,f,l\n",
        "5,inv_e,1,2,2026-12-0", /* torn */
    };
    for (size_t i = 0; i < sizeof inv / sizeof inv[0]; i++)
        mon_count_inv_line(&c, inv[i]);
    CHECK(c.investigations == 4 && c.inv_ok == 3 && c.inv_failed == 1 && c.bird == 1 &&
          c.no_bird == 1 && c.unknown == 1);

    /* Files: a missing file adds nothing. */
    char path[128];
    CHECK(make_temp_file(path, sizeof path, "monitor_counts") == 0);
    FILE *fp = fopen(path, "w");
    for (size_t i = 0; i < 7; i++)
        fputs(sensor[i], fp);
    fclose(fp);
    mon_counts d = {0};
    CHECK(mon_count_file(&d, path, false) == 0 && d.motion_episodes == 1 &&
          d.distance_readings == 3);
    CHECK(mon_count_file(&d, "build/tests/no_such_file.csv", true) == 0 && d.investigations == 0);
    unlink(path);
}

/* ---------- free-space fault (slice 4) ---------- */

static uint64_t fake_free_mb;
static int fake_free_fail;
static unsigned fake_free_calls;
static int fake_disk_free(const char *dir, uint64_t *mb)
{
    (void)dir;
    fake_free_calls++;
    if (fake_free_fail)
        return -1;
    *mb = fake_free_mb;
    return 0;
}

static void test_disk_fault(void)
{
    fixture f;
    mon_params p;
    mon_params_default(&p);
    p.disk_dir = "build"; /* real statvfs at init */
    p.min_free_mb = 500;
    p.heartbeat_ns = 60 * S;
    setup(&f, &p, NULL);
    CHECK(f.m.disk_known && f.m.disk_free_mb > 0); /* from the real file system */
    f.m.disk_free = fake_disk_free;
    fake_free_mb = 2000;
    fake_free_calls = 0;
    fake_free_fail = 0;

    mon_on_tick(&f.m, 0); /* first tick checks at once */
    CHECK(fake_free_calls == 1 && !mon_disk_low(&f.m) && f.m.disk_free_mb == 2000);
    mon_on_tick(&f.m, 5 * S); /* rate limit: every 10 s */
    CHECK(fake_free_calls == 1);

    fake_free_mb = 499;
    fake_now = 10 * S;
    mon_on_tick(&f.m, 10 * S);
    CHECK(fake_free_calls == 2 && mon_disk_low(&f.m));
    fake_now = 20 * S;
    mon_on_tick(&f.m, 20 * S); /* still low: not logged again */
    /* Unreadable: state kept, heartbeat says unknown. */
    fake_free_fail = 1;
    fake_now = 60 * S;
    mon_on_tick(&f.m, 60 * S);
    CHECK(mon_disk_low(&f.m) && !f.m.disk_known);
    fake_free_fail = 0;
    fake_free_mb = 500; /* exactly the floor: enough */
    fake_now = 70 * S;
    mon_on_tick(&f.m, 70 * S);
    CHECK(!mon_disk_low(&f.m));
    fake_now = 120 * S;
    mon_on_tick(&f.m, 120 * S);
    char faults[64];
    mon_active_faults(&f.m, faults, sizeof faults);
    CHECK(strcmp(faults, "none") == 0);

    char *L = contents(&f);
    CHECK(L && count(L, "level=warn event=storage_low target=disk reason=low_free_space "
                        "free_mb=499 min_mb=500\n") == 1);
    CHECK(count(L, "level=info event=storage_ok target=disk down_s=60.0 free_mb=500\n") == 1);
    CHECK(count(L, "event=heartbeat seq=1 uptime_s=60 faults=disk disk_free_mb=unknown ") == 1);
    CHECK(count(L, "event=heartbeat seq=2 uptime_s=120 faults=none disk_free_mb=500 ") == 1);
    CHECK(f.m.total.faults == 1);
    free(L);
    teardown(&f);

    /* Without disk_dir: no check, no field. */
    setup(&f, NULL, NULL);
    f.m.disk_free = fake_disk_free;
    fake_free_calls = 0;
    mon_on_tick(&f.m, 3600 * S);
    CHECK(fake_free_calls == 0 && !mon_disk_low(&f.m));
    L = contents(&f);
    CHECK(L && count(L, "disk_free_mb") == 0);
    free(L);
    teardown(&f);
}

/* Heartbeats keep a fixed schedule (slice 4): late ticks do not accumulate
 * drift; a long stall gives one heartbeat, then a full interval. */
static void hb_hook(void *ctx, runlog_line *ln)
{
    (*(int *)ctx)++;
    runlog_str(ln, "proc_test", "up");
}

static void test_heartbeat_schedule(void)
{
    fixture f;
    mon_params p;
    mon_params_default(&p);
    p.heartbeat_ns = 3600 * S;
    setup(&f, &p, NULL);
    int hook_calls = 0;
    f.m.hb_extra = hb_hook;
    f.m.hb_extra_ctx = &hook_calls;
    /* Each heartbeat tick arrives 70 ms late. */
    for (int i = 1; i <= 48; i++) {
        uint64_t t = (uint64_t)i * 3600 * S + 70 * MS;
        mon_on_tick(&f.m, t - 100 * MS); /* just before: nothing */
        mon_on_tick(&f.m, t);
    }
    CHECK(f.m.heartbeats == 48 && hook_calls == 48);
    CHECK(f.m.next_hb_ns == 49 * 3600 * S); /* no drift: 48 x 70 ms not added */
    /* A stall over three intervals: one heartbeat, the next a full interval on. */
    mon_on_tick(&f.m, 52 * 3600 * S + 5 * S);
    CHECK(f.m.heartbeats == 49 && f.m.next_hb_ns == 53 * 3600 * S + 5 * S);
    mon_on_tick(&f.m, 52 * 3600 * S + 6 * S);
    CHECK(f.m.heartbeats == 49);
    char *L = contents(&f);
    CHECK(L && count(L, " faults=none proc_test=up ") == 49);
    free(L);
    teardown(&f);
}

int main(void)
{
    test_heartbeat_schedule();
    test_disk_fault();
    test_defaults();
    test_hcsr04_fault();
    test_pir_stuck();
    test_camera_and_investigation_line();
    test_storage_watcher();
    test_heartbeat();
    test_restore_counts();
    TEST_DONE("test_monitor");
}
