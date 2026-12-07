/* Mocked-hardware: the integrated system. Scripted PIR + HC-SR04 edges go
 * through the real pipeline; its hooks drive the real decision policy and the
 * real runner, which starts a fake worker (fakes/fake_investigate) as a child
 * process and writes the unified result row. */
#include "harness.h"
#include "hcsr04.h"
#include "investigator.h"

#include <dirent.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

#define FAKE_WORKER "build/tests/mock/fakes/fake_investigate"
#define ECHO_DELAY (500 * US)
#define WIDTH_60CM (3600 * US)  /* 61.74 cm (3.5 ms = 60.025 sits on a rounding edge) */
#define WIDTH_240CM (14 * MS)   /* 240.10 cm */

typedef struct {
    char        dir[64];
    char        results[128];
    char       *sensor_csv;
    char       *rows;          /* results file contents */
    inv_runner_stats stats;
    bool        busy_after_run; /* worker still running when the pipeline returned */
    double      run_real_ms;    /* real time spent in pipeline_run */
    char        log[512];       /* last log path */
    uint64_t    skipped;        /* triggers not run (suspended) */
    unsigned    on_skip_calls;
    double      skip_cm;        /* distance of the last skipped trigger */
} inv_run;

typedef struct {
    const char *mode;
    const char *worker;
    range_policy range;
    uint64_t    echo_width;
    bool        motion;
    bool        hooks;          /* false: plain pipeline (no investigation at all) */
    uint64_t    timeout_ns;
    uint64_t    cooldown_ns;
    bool        interrupt;      /* stop flag set before finishing */
    bool        suspend;        /* inv_session.suspended says yes (e.g. disk low) */
    bool        two_episodes;   /* motion 200-700 ms and 1000-1450 ms instead of 200-1200 */
    const char *extra;          /* one extra worker argument */
} scenario;

static bool always_suspended(void *ctx)
{
    (void)ctx;
    return true;
}

static void count_skip(void *ctx, const inv_trigger *t)
{
    inv_run *out = ctx;
    out->on_skip_calls++;
    out->skip_cm = t->distance_cm;
}

static double real_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static void remove_dir(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[512];
    while (d && (e = readdir(d))) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) {
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            unlink(p);
        }
    }
    if (d)
        closedir(d);
    rmdir(dir);
}

static void run_scenario(const scenario *sc, inv_run *out)
{
    memset(out, 0, sizeof *out);
    snprintf(out->dir, sizeof out->dir, "build/tests/inv_XXXXXX");
    if (!mkdtemp(out->dir)) {
        perror("mkdtemp");
        test_failures++;
        return;
    }
    snprintf(out->results, sizeof out->results, "%s/investigations.csv", out->dir);
    setenv("FAKE_INV_MODE", sc->mode ? sc->mode : "bird", 1);

    gpio_backend *b = new_mock(50 * US);
    if (!b) {
        test_failures++;
        return;
    }
    gpio_mock_set_echo(b, ECHO_DELAY, sc->echo_width ? sc->echo_width : WIDTH_60CM);
    if (sc->motion && sc->two_episodes) {
        gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_RISING, 200 * MS);
        gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_FALLING, 700 * MS);
        gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_RISING, 1000 * MS);
        gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_FALLING, 1450 * MS);
    } else if (sc->motion) {
        gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_RISING, 200 * MS);
        gpio_mock_push_edge(b, PIN_PIR, GPIO_EDGE_FALLING, 1200 * MS);
    }
    char sensor_path[128];
    csv_store store;
    if (make_temp_file(sensor_path, sizeof sensor_path, "inv_sensor") < 0 ||
        csv_store_open(&store, sensor_path) < 0) {
        test_failures++;
        b->close(b);
        return;
    }
    mono_clock clk = gpio_mock_clock(b);
    pipeline_config cfg = {
        .mode = PIPE_IRQ,
        .duration_ns = 1500 * MS,
        .range = sc->range ? sc->range : RANGE_ON_MOTION,
        .range_interval_ns = 100 * MS,
        .alert_cm = 200,
    };

    static inv_session s;
    inv_params ip;
    inv_params_default(&ip);
    ip.cooldown_ns = sc->cooldown_ns ? sc->cooldown_ns : ip.cooldown_ns;
    inv_runner_config rc = {
        .worker = sc->worker ? sc->worker : FAKE_WORKER,
        .out_csv = out->results,
        .log_dir = out->dir,
        .clip_s = 3,
        .timeout_ns = sc->timeout_ns ? sc->timeout_ns : 10 * 1000 * MS,
        .grace_ns = 200 * MS,
        .clk = &clk,
        .extra_args = {sc->extra, NULL},
    };
    if (sc->hooks) {
        CHECK(inv_session_open(&s, &ip, &rc) == 0);
        cfg.hooks = (pipeline_hooks){inv_session_on_event, inv_session_on_tick, &s};
        if (sc->suspend) {
            s.suspended = always_suspended;
            s.on_skip = count_skip;
            s.suspend_ctx = out;
        }
    }
    pipeline_stats st;
    double t0 = real_ms();
    CHECK(pipeline_run(&cfg, b, &clk, &store, NULL, &st) == 0);
    out->run_real_ms = real_ms() - t0;
    if (sc->hooks) {
        out->busy_after_run = inv_runner_busy(&s.run);
        volatile sig_atomic_t stop = sc->interrupt;
        inv_runner_finish(&s.run, &stop);
        CHECK(!inv_runner_busy(&s.run));
        inv_runner_close(&s.run);
        out->stats = s.run.stats;
        out->skipped = s.skipped;
        snprintf(out->log, sizeof out->log, "%s", s.run.log_path);
        out->rows = read_file(out->results);
    }
    csv_store_close(&store);
    out->sensor_csv = read_file(sensor_path);
    unlink(sensor_path);
    b->close(b);
}

static void done(inv_run *r)
{
    free(r->sensor_csv);
    free(r->rows);
    if (r->dir[0])
        remove_dir(r->dir);
}

/* Field k (0-based) of data row `row` (1 = first after the header). Fields in
 * these tests contain no quotes or commas. */
static bool field(const char *csv, int row, int k, char *buf, size_t n)
{
    const char *p = csv;
    for (int i = 0; p && i < row; i++) {
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    if (!p || !*p)
        return false;
    for (int i = 0; i < k; i++) {
        p = strpbrk(p, ",\n");
        if (!p || *p == '\n')
            return false;
        p++;
    }
    size_t len = strcspn(p, ",\n");
    if (len >= n)
        len = n - 1;
    memcpy(buf, p, len);
    buf[len] = '\0';
    return true;
}

static int data_rows(const char *csv)
{
    int n = -1; /* header */
    for (const char *p = csv; p && *p; p++)
        n += *p == '\n';
    return n;
}

enum { F_EVENT_ID = 0, F_DIST = 5, F_READINGS = 6, F_SPAWN = 7, F_STATUS = 9, F_EXIT = 10,
       F_VERDICT = 11, F_NFRAMES = 13, F_LOG = 19 };

static void expect_row(const inv_run *r, const char *status, const char *exit_code,
                       const char *verdict)
{
    char f[512];
    CHECK(r->rows && data_rows(r->rows) == 1);
    if (!r->rows)
        return;
    CHECK(field(r->rows, 1, F_STATUS, f, sizeof f) && strcmp(f, status) == 0);
    if (strcmp(f, status) != 0)
        fprintf(stderr, "  status: want %s got %s\n", status, f);
    CHECK(field(r->rows, 1, F_EXIT, f, sizeof f) && strcmp(f, exit_code) == 0);
    CHECK(field(r->rows, 1, F_VERDICT, f, sizeof f) && strcmp(f, verdict) == 0);
    CHECK(field(r->rows, 1, F_DIST, f, sizeof f) && strcmp(f, "61.74") == 0);
    CHECK(field(r->rows, 1, F_READINGS, f, sizeof f) && strcmp(f, "2") == 0);
}

static void test_bird(void)
{
    inv_run r;
    run_scenario(&(scenario){.mode = "bird", .motion = true, .hooks = true}, &r);
    expect_row(&r, "ok", "0", "bird");
    CHECK(r.stats.started == 1 && r.stats.finished == 1 && r.stats.spawn_errors == 0);
    char f[512];
    CHECK(field(r.rows, 1, F_NFRAMES, f, sizeof f) && strcmp(f, "6") == 0);
    CHECK(field(r.rows, 1, F_SPAWN, f, sizeof f) && f[0] != '\0');
    CHECK(field(r.rows, 1, F_LOG, f, sizeof f) && strcmp(f, r.log) == 0);
    char *log = read_file(r.log);
    CHECK(log && strstr(log, "args: --clip-s=3") && strstr(log, "result.verdict=bird"));
    free(log);
    /* The sensors went on: threat (first close echo) and distance rows after it. */
    CHECK(r.sensor_csv && strstr(r.sensor_csv, ",threat,"));
    int distances = 0;
    for (const char *p = r.sensor_csv; p && (p = strstr(p, ",distance,")); p++)
        distances++;
    CHECK(distances >= 8); /* ~10 triggers during 1 s of motion */
    done(&r);

    run_scenario(&(scenario){.mode = "nobird", .motion = true, .hooks = true}, &r);
    expect_row(&r, "ok", "0", "no_bird");
    done(&r);
}

/* The sensor loop does not wait for the worker. */
static void test_not_blocking(void)
{
    setenv("FAKE_INV_MS", "400", 1);
    inv_run r;
    run_scenario(&(scenario){.mode = "slow", .motion = true, .hooks = true}, &r);
    CHECK(r.busy_after_run);     /* the pipeline finished while the worker slept */
    CHECK(r.run_real_ms < 300);  /* ... it did not wait the 400 ms */
    expect_row(&r, "ok", "0", "bird"); /* and finish() still collected it */
    done(&r);
}

static void test_no_trigger(void)
{
    inv_run r;
    /* Motion, but the object is beyond --alert-cm. */
    run_scenario(&(scenario){.motion = true, .echo_width = WIDTH_240CM, .hooks = true}, &r);
    CHECK(r.rows && data_rows(r.rows) == 0 && r.stats.started == 0);
    CHECK(r.sensor_csv && strstr(r.sensor_csv, ",distance,240.10,"));
    done(&r);
    /* Close echoes without motion (ranging forced on): the PIR must agree. */
    run_scenario(&(scenario){.motion = false, .range = RANGE_ALWAYS, .hooks = true}, &r);
    CHECK(r.rows && data_rows(r.rows) == 0 && r.stats.started == 0);
    CHECK(r.sensor_csv && strstr(r.sensor_csv, ",distance,61.74,"));
    done(&r);
    /* Default gating: no motion, no ranging, nothing. */
    run_scenario(&(scenario){.motion = false, .hooks = true}, &r);
    CHECK(r.rows && data_rows(r.rows) == 0 && !strstr(r.sensor_csv, ",distance,"));
    done(&r);
}

static void test_failures_recorded(void)
{
    inv_run r;
    run_scenario(&(scenario){.mode = "camera_fail", .motion = true, .hooks = true}, &r);
    expect_row(&r, "camera_error", "2", "");
    done(&r);

    run_scenario(&(scenario){.mode = "crash", .motion = true, .hooks = true}, &r);
    expect_row(&r, "crashed", "", "");
    done(&r);

    run_scenario(&(scenario){.mode = "silent", .motion = true, .hooks = true}, &r);
    expect_row(&r, "bad_output", "0", "");
    done(&r);

    /* Watchdog: SIGINT at the deadline; the fake exits 5 on SIGINT. */
    run_scenario(&(scenario){.mode = "hang", .motion = true, .hooks = true,
                             .timeout_ns = 200 * MS}, &r);
    expect_row(&r, "timeout", "5", "");
    done(&r);

    /* Ignores SIGINT: SIGKILL after the grace period; no exit code. */
    double t0 = real_ms();
    run_scenario(&(scenario){.mode = "hang_hard", .motion = true, .hooks = true,
                             .timeout_ns = 200 * MS}, &r);
    expect_row(&r, "timeout", "", "");
    CHECK(real_ms() - t0 < 3000);
    done(&r);

    /* Missing worker: recorded as spawn_error, no exit code or spawn latency. */
    run_scenario(&(scenario){.worker = "build/tests/mock/fakes/no_such_worker", .motion = true,
                             .hooks = true}, &r);
    expect_row(&r, "spawn_error", "", "");
    CHECK(r.stats.spawn_errors == 1 && r.stats.started == 1);
    char f[64];
    CHECK(field(r.rows, 1, F_SPAWN, f, sizeof f) && f[0] == '\0');
    done(&r);

    /* Ctrl-C while the worker runs: interrupted, reaped. */
    run_scenario(&(scenario){.mode = "hang", .motion = true, .hooks = true, .interrupt = true},
                 &r);
    expect_row(&r, "interrupted", "5", "");
    done(&r);
}

/* Without --investigate (no hooks) the sensor CSV is byte-identical. */
static void test_hooks_do_not_change_sensor_csv(void)
{
    inv_run with, without;
    run_scenario(&(scenario){.mode = "bird", .motion = true, .hooks = true}, &with);
    run_scenario(&(scenario){.motion = true, .hooks = false}, &without);
    CHECK(with.sensor_csv && without.sensor_csv &&
          strcmp(with.sensor_csv, without.sensor_csv) == 0);
    CHECK(without.rows == NULL);
    struct stat st;
    CHECK(stat(without.results, &st) != 0); /* no results file at all */
    done(&with);
    done(&without);
}

/* Disk nearly full (slice 4): the trigger is not run, no row, the sensors go
 * on, and the trigger is closed (one skip per episode, not one per reading). */
static void test_suspended(void)
{
    inv_run r;
    run_scenario(&(scenario){.mode = "bird", .motion = true, .hooks = true, .suspend = true}, &r);
    CHECK(r.stats.started == 0 && r.skipped == 1 && r.on_skip_calls == 1);
    CHECK_NEAR(r.skip_cm, 61.74, 0.01);
    CHECK(r.rows && data_rows(r.rows) == 0);
    CHECK(r.sensor_csv && strstr(r.sensor_csv, ",threat,"));
    done(&r);

    /* A skip ends like an investigation (cooldown, then free again): the next
     * episode after the 100 ms cooldown is evaluated, and skipped, too. */
    run_scenario(&(scenario){.mode = "bird", .motion = true, .hooks = true, .suspend = true,
                             .two_episodes = true, .cooldown_ns = 100 * MS},
                 &r);
    CHECK(r.stats.started == 0 && r.skipped == 2 && r.on_skip_calls == 2);
    done(&r);
}

/* --frames=delete reaches the worker. */
static void test_extra_arg(void)
{
    inv_run r;
    run_scenario(&(scenario){.mode = "bird", .motion = true, .hooks = true,
                             .extra = "--frames=delete"},
                 &r);
    expect_row(&r, "ok", "0", "bird");
    char *log = read_file(r.log);
    CHECK(log && strstr(log, "args: --clip-s=3 --frames=delete"));
    free(log);
    done(&r);
}

int main(void)
{
    test_suspended();
    test_extra_arg();
    test_bird();
    test_not_blocking();
    test_no_trigger();
    test_failures_recorded();
    test_hooks_do_not_change_sensor_csv();
    TEST_DONE("test_investigation");
}
