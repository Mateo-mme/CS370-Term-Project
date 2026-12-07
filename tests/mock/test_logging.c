/* Mocked-hardware: storage and logging (slice 2). The real pipeline runs over
 * the scripted gpio_mock with the monitor (and, where needed, the real
 * investigation runner with the fake worker) attached through the pipeline
 * hooks, the same way crop_guard wires them. */
#include "harness.h"
#include "hcsr04.h"
#include "investigator.h"
#include "monitor.h"
#include "runlog.h"

#include <stdlib.h>

#define FAKE_WORKER "build/tests/mock/fakes/fake_investigate"
#define S (1000 * MS)

/* Same dispatch as crop_guard's app_ctx (main.c). */
typedef struct {
    monitor              *mon;
    inv_session          *inv;
    const pipeline_stats *stats;
} app;

static void on_event(void *ctx, const event_record *r)
{
    app *a = ctx;
    mon_on_event(a->mon, r);
    if (a->inv)
        inv_session_on_event(a->inv, r);
}

static void on_tick(void *ctx, uint64_t now)
{
    app *a = ctx;
    mon_on_tick(a->mon, now);
    mon_on_store_stats(a->mon, a->stats->events, a->stats->store_errors, now);
    if (a->inv)
        inv_session_on_tick(a->inv, now);
}

static void on_done(void *ctx, const inv_row *row, bool stored)
{
    mon_on_investigation(ctx, row, stored);
}

static int count(const char *s, const char *needle)
{
    int n = 0;
    for (const char *p = s; p && (p = strstr(p, needle)); p += strlen(needle))
        n++;
    return n;
}

typedef struct {
    uint64_t echo_width;  /* 0 = the HC-SR04 never answers */
    bool     motion;
    range_policy range;
    bool     hooks;
    const char *results;  /* non-NULL: investigate, appending to this file */
    const char *log_path; /* system log */
    unsigned fault_echoes;
    uint64_t heartbeat_ns;
} session;

typedef struct {
    char      *sensor_csv;
    mon_counts total;
    int        open_rc;
    uint64_t   next_event_id;
} session_out;

static void run_session(const session *se, session_out *out)
{
    memset(out, 0, sizeof *out);
    setenv("FAKE_INV_MODE", "bird", 1);
    gpio_backend *b = new_mock(50 * US);
    gpio_mock_set_echo(b, 500 * US, se->echo_width);
    if (se->motion) {
        gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_RISING, 200 * MS);
        gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_FALLING, 1200 * MS);
    }
    char sensor_path[128];
    csv_store store;
    if (make_temp_file(sensor_path, sizeof sensor_path, "log_sensor") < 0 ||
        csv_store_open(&store, sensor_path) < 0) {
        test_failures++;
        b->close(b);
        return;
    }
    mono_clock clk = gpio_mock_clock(b);
    pipeline_config cfg = {
        .mode = PIPE_IRQ,
        .duration_ns = 3 * S,
        .range = se->range ? se->range : RANGE_ON_MOTION,
        .range_interval_ns = 100 * MS,
        .alert_cm = 200,
    };
    pipeline_stats st = {0};
    static runlog log;
    static monitor mon;
    static inv_session inv;
    app a = {.mon = &mon, .stats = &st};
    if (se->hooks) {
        CHECK(runlog_open(&log, se->log_path) == 0);
        mon_counts restored = {0};
        if (se->results)
            mon_count_file(&restored, se->results, true);
        mon_count_file(&restored, sensor_path, false);
        mon_params mp;
        mon_params_default(&mp);
        mp.fault_echoes = se->fault_echoes ? se->fault_echoes : mp.fault_echoes;
        mp.heartbeat_ns = se->heartbeat_ns ? se->heartbeat_ns : mp.heartbeat_ns;
        mon_init(&mon, &mp, &log, &clk, &restored, clk.now(clk.ctx));
        if (se->results) {
            inv_params ip;
            inv_params_default(&ip);
            inv_runner_config rc = {
                .worker = FAKE_WORKER,
                .out_csv = se->results,
                .log_dir = "build/tests",
                .clip_s = 3,
                .timeout_ns = 10 * S,
                .grace_ns = 200 * MS,
                .clk = &clk,
                .on_done = on_done,
                .on_done_ctx = &mon,
            };
            out->open_rc = inv_session_open(&inv, &ip, &rc);
            if (out->open_rc != 0) {
                runlog_close(&log);
                csv_store_close(&store);
                unlink(sensor_path);
                b->close(b);
                return;
            }
            out->next_event_id = inv.run.next_event_id;
            a.inv = &inv;
        }
        cfg.hooks = (pipeline_hooks){on_event, on_tick, &a};
    }
    CHECK(pipeline_run(&cfg, b, &clk, &store, NULL, &st) == 0);
    if (a.inv) {
        inv_runner_finish(&inv.run, NULL);
        unlink(inv.run.log_path); /* the fake worker's log */
        inv_runner_close(&inv.run);
    }
    if (se->hooks) {
        out->total = mon.total;
        runlog_close(&log);
    }
    csv_store_close(&store);
    out->sensor_csv = read_file(sensor_path);
    unlink(sensor_path);
    b->close(b);
}

/* HC-SR04 never answers: one fault line, heartbeats on the virtual clock. */
static void test_fault_and_heartbeat(void)
{
    char logp[128];
    CHECK(make_temp_file(logp, sizeof logp, "log_system") == 0);
    session_out o;
    run_session(&(session){.echo_width = 0, .range = RANGE_ALWAYS, .hooks = true,
                           .log_path = logp, .fault_echoes = 5, .heartbeat_ns = 1 * S},
                &o);
    char *s = read_file(logp);
    CHECK(s && count(s, "level=warn event=sensor_fault sensor=hcsr04 reason=no_echo readings=5") == 1);
    CHECK(s && count(s, "sensor_recovered") == 0);
    CHECK(s && count(s, "event=heartbeat") >= 2 && count(s, "event=heartbeat") <= 3);
    CHECK(s && count(s, "event=heartbeat seq=1 uptime_s=1 faults=hcsr04 ") == 1);
    CHECK(o.total.range_timeouts >= 20 && o.total.range_timeouts == o.total.distance_readings);
    free(s);
    free(o.sensor_csv);
    unlink(logp);
}

/* The monitor only observes: the sensor CSV is byte-identical. */
static void test_sensor_csv_unchanged(void)
{
    char logp[128];
    CHECK(make_temp_file(logp, sizeof logp, "log_system") == 0);
    session_out with, without;
    run_session(&(session){.echo_width = 3600 * US, .motion = true, .hooks = true,
                           .log_path = logp, .heartbeat_ns = 1 * S},
                &with);
    run_session(&(session){.echo_width = 3600 * US, .motion = true}, &without);
    CHECK(with.sensor_csv && without.sensor_csv && strcmp(with.sensor_csv, without.sensor_csv) == 0);
    CHECK(with.total.motion_episodes == 1 && with.total.threats == 1 &&
          with.total.distance_readings >= 8);
    free(with.sensor_csv);
    free(without.sensor_csv);
    unlink(logp);
}

/* Two sessions on the same results file: event ids and counts continue, and
 * each investigation has its line in the system log. */
static void test_event_ids_continue(void)
{
    char logp[128], results[128];
    CHECK(make_temp_file(logp, sizeof logp, "log_system") == 0);
    CHECK(make_temp_file(results, sizeof results, "log_results") == 0);
    session se = {.echo_width = 3600 * US, .motion = true, .hooks = true, .results = results,
                  .log_path = logp};
    session_out o1, o2;
    run_session(&se, &o1);
    run_session(&se, &o2);
    CHECK(o1.open_rc == 0 && o1.next_event_id == 1);
    CHECK(o2.open_rc == 0 && o2.next_event_id == 2);
    CHECK(o1.total.investigations == 1 && o2.total.investigations == 2 && o2.total.bird == 2);

    char *rows = read_file(results);
    CHECK(rows && strncmp(rows, INV_CSV_HEADER, strlen(INV_CSV_HEADER)) == 0);
    CHECK(rows && count(rows, "\n1,inv_") == 1 && count(rows, "\n2,inv_") == 1);
    CHECK(rows && count(rows, INV_CSV_HEADER) == 1);
    free(rows);
    char *s = read_file(logp);
    CHECK(s && count(s, "level=info event=investigation event_id=1 ") == 1);
    CHECK(s && count(s, "level=info event=investigation event_id=2 ") == 1);
    CHECK(s && count(s, " trigger=both pir=1 distance_cm=61.74 classification=bird "
                        "video=data/video/fake.h264 status=ok ") == 2);
    free(s);
    free(o1.sensor_csv);
    free(o2.sensor_csv);
    unlink(logp);
    unlink(results);
}

/* A results file in the slice-1 format is refused and left untouched. */
static void test_old_format_refused(void)
{
    char logp[128], results[128];
    CHECK(make_temp_file(logp, sizeof logp, "log_system") == 0);
    CHECK(make_temp_file(results, sizeof results, "log_old") == 0);
    const char *old =
        "inv_id,t_motion_mono_ns,t_trigger_mono_ns,t_trigger_wall,trigger_distance_cm,"
        "close_readings,spawn_latency_ms,total_ms,status,worker_exit,verdict,rule,n_frames,"
        "n_fg_frames,mean_fg_frac,max_fg_frac,video,frames_dir,log\n"
        "inv_a,1,2,2026-12-07T15:42:51.949846Z,18.29,2,17.9,13210.7,ok,0,bird,r,6,6,0.08,0.08,v,f,l\n";
    FILE *f = fopen(results, "w");
    fputs(old, f);
    fclose(f);
    session_out o;
    run_session(&(session){.echo_width = 3600 * US, .motion = true, .hooks = true,
                           .results = results, .log_path = logp},
                &o);
    CHECK(o.open_rc == INV_OPEN_OLD_FORMAT);
    char *after = read_file(results);
    CHECK(after && strcmp(after, old) == 0);
    free(after);
    free(o.sensor_csv);
    unlink(logp);
    unlink(results);
}

int main(void)
{
    test_fault_and_heartbeat();
    test_sensor_csv_unchanged();
    test_event_ids_continue();
    test_old_format_refused();
    TEST_DONE("test_logging");
}
