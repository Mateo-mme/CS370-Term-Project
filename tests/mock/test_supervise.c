/* Supervision (slice 3): the real supervisor and multi_run, with
 * tests/mock/fakes/fake_sensor in place of crop_sensor (real processes, real
 * pipes, real CLOCK_MONOTONIC; short backoff/hung times so it runs in seconds). */
#include "../test_util.h"
#include "csv_store.h"
#include "guard_multi.h"
#include "mono_clock.h"
#include "monitor.h"
#include "runlog.h"
#include "supervisor.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MS 1000000ULL
#define S_NS 1000000000ULL
#define FAKE "build/tests/mock/fakes/fake_sensor"

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * S_NS + (uint64_t)t.tv_nsec;
}

static void nap_ms(long ms)
{
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
}

static int count(const char *hay, const char *needle)
{
    int n = 0;
    for (const char *p = hay; hay && (p = strstr(p, needle)); p++)
        n++;
    return n;
}

static void test_backoff(void)
{
    sup_params p;
    sup_params_default(&p);
    CHECK(sup_backoff_ns(&p, 1) == 1 * S_NS);
    CHECK(sup_backoff_ns(&p, 2) == 2 * S_NS);
    CHECK(sup_backoff_ns(&p, 3) == 4 * S_NS);
    CHECK(sup_backoff_ns(&p, 6) == 32 * S_NS);
    CHECK(sup_backoff_ns(&p, 7) == 60 * S_NS); /* capped */
    CHECK(sup_backoff_ns(&p, 500) == 60 * S_NS);
}

/* ---------- one supervised child ---------- */

typedef struct {
    int      started, up, down, start_failed, lines;
    char     last_reason[64];
    uint64_t last_delay;
} watch;

static void w_line(void *ctx, sup_child *c, const char *line, uint64_t now)
{
    (void)c, (void)line, (void)now;
    ((watch *)ctx)->lines++;
}

static void w_change(void *ctx, sup_child *c, sup_change what, uint64_t now)
{
    (void)now;
    watch *w = ctx;
    if (what == SUP_STARTED)
        w->started++;
    else if (what == SUP_UP)
        w->up++;
    else if (what == SUP_START_FAILED)
        w->start_failed++;
    else if (what == SUP_DOWN) {
        w->down++;
        snprintf(w->last_reason, sizeof w->last_reason, "%s", c->reason);
        w->last_delay = c->delay_ns;
    }
}

/* Services c every 10 ms until cond holds or timeout_ms passes. */
#define SERVICE_UNTIL(c, cb, cond, timeout_ms)                                    \
    do {                                                                          \
        uint64_t end_ = now_ns() + (uint64_t)(timeout_ms) * MS;                   \
        while (!(cond) && now_ns() < end_) {                                      \
            sup_service((c), now_ns(), (cb));                                     \
            nap_ms(10);                                                           \
        }                                                                         \
    } while (0)

static void run_child(const char *mode, sup_child *c, watch *w, sup_callbacks *cb)
{
    setenv("FAKE_SENSOR_PIR", mode, 1);
    static char *argv[] = {FAKE, "--sensor=pir", NULL};
    sup_params p = {.backoff_min_ns = 200 * MS, .backoff_max_ns = 800 * MS,
                    .stable_ns = 60 * S_NS, .hung_ns = 400 * MS};
    memset(w, 0, sizeof *w);
    *cb = (sup_callbacks){.on_line = w_line, .on_change = w_change, .ctx = w};
    sup_child_init(c, "pir", argv, &p, now_ns());
}

static void test_child_emit_and_stop(void)
{
    sup_child c;
    watch w;
    sup_callbacks cb;
    run_child("emit", &c, &w, &cb);
    SERVICE_UNTIL(&c, &cb, w.lines >= 5, 2000);
    CHECK(w.started == 1 && w.up == 1 && w.down == 0);
    CHECK(c.up && c.running && c.pid > 0);
    CHECK(sup_fd(&c) >= 0);
    CHECK(sup_send(&c, "range on\n") == 0);
    pid_t pid = c.pid;
    uint64_t t = now_ns();
    sup_stop(&c, 2 * S_NS); /* closes stdin: the fake exits on EOF */
    CHECK(now_ns() - t < 1 * S_NS);
    CHECK(!c.running && sup_fd(&c) == -1 && sup_send(&c, "x\n") == -1);
    CHECK(kill(pid, 0) == -1); /* reaped: no zombie, no process */
}

static void test_child_crash_backoff(void)
{
    sup_child c;
    watch w;
    sup_callbacks cb;
    run_child("crash", &c, &w, &cb);
    SERVICE_UNTIL(&c, &cb, w.down >= 1, 2000);
    CHECK(w.up == 1 && w.down == 1);
    CHECK(strcmp(w.last_reason, "exit:1") == 0);
    CHECK(w.last_delay == 200 * MS);
    CHECK(!c.running && c.failures == 1);
    /* Restarted after the delay, crashes again: delay doubles, then caps. */
    SERVICE_UNTIL(&c, &cb, w.down >= 4, 6000);
    CHECK(w.started == 4 && w.down == 4);
    CHECK(w.last_delay == 800 * MS); /* 200, 400, 800, 800 */
    CHECK(c.failures == 4);
    sup_stop(&c, S_NS);
}

static void test_child_killed(void)
{
    sup_child c;
    watch w;
    sup_callbacks cb;
    run_child("emit", &c, &w, &cb);
    SERVICE_UNTIL(&c, &cb, w.up == 1, 2000);
    CHECK(sup_kill(&c) == 0);
    SERVICE_UNTIL(&c, &cb, w.down == 1, 2000);
    CHECK(strcmp(w.last_reason, "signal:9") == 0);
    SERVICE_UNTIL(&c, &cb, w.up == 2, 2000); /* back after 200 ms */
    CHECK(w.started == 2 && c.up && c.downs == 1);
    sup_stop(&c, S_NS);
}

static void test_child_hang(void)
{
    sup_child c;
    watch w;
    sup_callbacks cb;
    run_child("hang", &c, &w, &cb);
    uint64_t t = now_ns();
    SERVICE_UNTIL(&c, &cb, w.down == 1, 3000);
    uint64_t took = now_ns() - t;
    CHECK(w.up == 1 && w.down == 1);
    CHECK(strcmp(w.last_reason, "hung") == 0);
    CHECK(took >= 400 * MS && took < 1500 * MS);
    sup_stop(&c, S_NS);
}

static void test_child_silent(void)
{
    sup_child c;
    watch w;
    sup_callbacks cb;
    run_child("silent", &c, &w, &cb);
    SERVICE_UNTIL(&c, &cb, w.down == 1, 3000);
    CHECK(w.up == 0 && strcmp(w.last_reason, "no_hello") == 0);
    sup_stop(&c, S_NS);
}

static void test_child_gpio_busy(void)
{
    sup_child c;
    watch w;
    sup_callbacks cb;
    run_child("gpio_busy", &c, &w, &cb);
    SERVICE_UNTIL(&c, &cb, w.down == 1, 2000);
    CHECK(strcmp(w.last_reason, "exit:3(gpio_unavailable)") == 0);
    CHECK(w.up == 0);
    sup_stop(&c, S_NS);
}

static void test_child_exec_fails(void)
{
    static char *argv[] = {"build/tests/mock/fakes/no_such_program", "--sensor=pir", NULL};
    sup_params p = {.backoff_min_ns = 200 * MS, .backoff_max_ns = 800 * MS,
                    .stable_ns = 60 * S_NS, .hung_ns = 400 * MS};
    sup_child c;
    watch w = {0};
    sup_callbacks cb = {.on_line = w_line, .on_change = w_change, .ctx = &w};
    sup_child_init(&c, "pir", argv, &p, now_ns());
    sup_service(&c, now_ns(), &cb);
    CHECK(w.start_failed == 1 && w.down == 1);
    CHECK(strncmp(w.last_reason, "exec:", 5) == 0);
    CHECK(!c.running && sup_fd(&c) == -1);
    sup_stop(&c, S_NS);
}

/* ---------- multi_run: the whole parent loop ---------- */

typedef struct {
    int      events, ticks, motion, distance, threats;
    monitor *mon; /* optional: fed like main.c's app_ctx does */
} hook_counts;

static void h_event(void *ctx, const event_record *r)
{
    hook_counts *h = ctx;
    h->events++;
    h->motion += r->kind == EV_MOTION_START;
    h->distance += r->kind == EV_DISTANCE;
    h->threats += r->kind == EV_THREAT;
    if (h->mon)
        mon_on_event(h->mon, r);
}

static void h_tick(void *ctx, uint64_t now)
{
    hook_counts *h = ctx;
    h->ticks++;
    if (h->mon)
        mon_on_tick(h->mon, now);
}

typedef struct {
    char        log[128], csv[128], pids[160];
    char       *log_text, *csv_text;
    pipeline_stats st;
    multi_state ms;
    hook_counts h;
    bool        with_hc;
} multi_result;

/* Heartbeat liveness, as main.c wires it (slice 4). */
static void hb_liveness(void *ctx, runlog_line *ln)
{
    multi_result *r = ctx;
    multi_put_liveness(&r->ms, r->with_hc, ln);
}

static uint64_t hb_every_ms; /* 0 = monitor default (no heartbeats in a test) */

static void run_multi_mon(multi_result *res, const char *pir_mode, const char *hc_mode,
                          range_policy range, uint64_t duration_ms, volatile sig_atomic_t *stop,
                          bool with_monitor)
{
    memset(res, 0, sizeof *res);
    setenv("FAKE_SENSOR_PIR", pir_mode, 1);
    setenv("FAKE_SENSOR_HCSR04", hc_mode, 1);
    char dir[] = "build/tests/supdirXXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    setenv("FAKE_SENSOR_DIR", dir, 1);
    if (make_temp_file(res->log, sizeof res->log, "sup_log") < 0 ||
        make_temp_file(res->csv, sizeof res->csv, "sup_csv") < 0)
        return;
    snprintf(res->pids, sizeof res->pids, "%s/pids", dir);
    static runlog log;
    CHECK(runlog_open(&log, res->log) == 0);
    log.mirror_all = false;
    csv_store store;
    CHECK(csv_store_open(&store, res->csv) == 0);
    mono_clock clk = mono_clock_real();
    static monitor mon;
    if (with_monitor) {
        mon_params mp;
        mon_params_default(&mp);
        mp.fault_echoes = 3;
        if (hb_every_ms)
            mp.heartbeat_ns = hb_every_ms * MS;
        mon_counts none = {0};
        mon_init(&mon, &mp, &log, &clk, &none, clk.now(clk.ctx));
        res->with_hc = range != RANGE_OFF;
        mon.hb_extra = hb_liveness;
        mon.hb_extra_ctx = res;
        res->h.mon = &mon;
    }
    multi_config cfg = {
        .sensor_bin = FAKE,
        .mode = PIPE_IRQ,
        .range_ms = 100,
        .poll_us = 1000,
        .range = range,
        .alert_cm = 200,
        .duration_ns = duration_ms * MS,
        .startup_grace_ns = 300 * MS,
        .pid_file = res->pids,
        .sup = {.backoff_min_ns = 300 * MS, .backoff_max_ns = 2 * S_NS, .stable_ns = 60 * S_NS,
                .hung_ns = 500 * MS},
    };
    multi_deps d = {
        .store = &store,
        .clk = &clk,
        .hooks = {.on_event = h_event, .on_tick = h_tick, .ctx = &res->h},
        .log = &log,
        .mon = with_monitor ? &mon : NULL,
    };
    CHECK(multi_run(&cfg, &d, stop, &res->st, &res->ms) == 0);
    csv_store_close(&store);
    runlog_close(&log);
    res->log_text = read_file(res->log);
    res->csv_text = read_file(res->csv);
    CHECK(access(res->pids, F_OK) != 0); /* removed at the end */
    char marker[200];
    snprintf(marker, sizeof marker, "%s/pir.crashed", dir);
    unlink(marker);
    snprintf(marker, sizeof marker, "%s/hcsr04.crashed", dir);
    unlink(marker);
    rmdir(dir);
}

static void run_multi(multi_result *res, const char *pir_mode, const char *hc_mode,
                      range_policy range, uint64_t duration_ms, volatile sig_atomic_t *stop)
{
    run_multi_mon(res, pir_mode, hc_mode, range, duration_ms, stop, false);
}

static void free_multi(multi_result *r)
{
    free(r->log_text);
    free(r->csv_text);
    unlink(r->log);
    unlink(r->csv);
}

static void test_multi_normal(void)
{
    multi_result r;
    run_multi(&r, "emit", "emit", RANGE_ON_MOTION, 1500, NULL);
    const char *L = r.log_text;
    CHECK(L && count(L, "event=process_start name=pir") == 1);
    CHECK(count(L, "event=process_up name=pir") == 1);
    CHECK(count(L, "event=process_up name=hcsr04") == 1);
    CHECK(count(L, "process_exit") == 0 && count(L, "degraded") == 0);
    /* Motion 300..900 ms: ranging only then (gated by "range on/off"). */
    CHECK(r.h.motion == 1 && r.st.pir_edges == 2);
    CHECK(r.h.distance >= 3 && r.h.distance <= 8);
    CHECK(r.h.threats == 1 && r.st.threats == 1); /* fusion: one per episode */
    CHECK(r.st.events == (uint64_t)r.h.events && r.st.store_errors == 0);
    CHECK(r.h.ticks >= 10); /* at least every 100 ms */
    CHECK(r.csv_text && count(r.csv_text, ",motion_start,") == 1);
    CHECK(count(r.csv_text, ",motion_end,") == 1);
    CHECK(count(r.csv_text, ",threat,") == 1);
    CHECK(count(r.csv_text, ",distance,") == r.h.distance);
    CHECK(r.ms.bad_lines == 0 && r.ms.foreign_events == 0);
    free_multi(&r);
}

static void test_multi_pir_crash_recovers(void)
{
    multi_result r;
    run_multi(&r, "crash_once", "emit", RANGE_ON_MOTION, 2500, NULL);
    const char *L = r.log_text;
    CHECK(L && count(L, "event=process_exit name=pir") == 1);
    CHECK(count(L, "reason=exit:1 failures_in_row=1 restart_in_s=0.3") == 1);
    CHECK(count(L, "event=degraded mode=distance_only pir=down hcsr04=up") == 1);
    CHECK(count(L, "event=process_up name=pir") == 2);
    CHECK(count(L, "event=restored mode=both pir=up hcsr04=up") == 1);
    /* Order: exit -> degraded -> restart -> restored. */
    const char *e = strstr(L, "event=process_exit name=pir");
    const char *g = strstr(L, "event=degraded");
    const char *u = e ? strstr(e, "event=process_up name=pir") : NULL;
    const char *o = strstr(L, "event=restored");
    CHECK(e && g && u && o && e < g && g < u && u < o);
    /* While the PIR was down, the HC-SR04 ranged continuously (distance-only). */
    CHECK(r.h.distance >= 2);
    /* Each PIR process reported its motion_start (the first at 300 ms, just
     * before it crashed at 400 ms; the restarted one 300 ms after its start). */
    CHECK(r.h.motion == 2);
    /* No threats from a stale "motion" while the PIR process was down: at most
     * one per reported episode. */
    CHECK(r.h.threats >= 1 && r.h.threats <= r.h.motion);
    free_multi(&r);
}

/* Every heartbeat says which processes are alive: the PIR process crashes at
 * ~400 ms and is restarted 300 ms later. */
static void test_multi_liveness(void)
{
    multi_result r;
    hb_every_ms = 100;
    run_multi_mon(&r, "crash_once", "emit", RANGE_ON_MOTION, 2000, NULL, true);
    hb_every_ms = 0;
    const char *L = r.log_text;
    int hbs = L ? count(L, "event=heartbeat") : 0;
    CHECK(hbs >= 12);
    CHECK(count(L, " proc_crop_guard=up pid_crop_guard=") == hbs);
    CHECK(count(L, " proc_hcsr04=up ") == hbs && count(L, " restarts_hcsr04=0 ") == hbs);
    CHECK(count(L, " proc_pir=down pid_pir=0 restarts_pir=1 ") >= 1);
    CHECK(count(L, " restarts_hcsr04=0 mode=distance_only") >= 1);
    CHECK(count(L, " proc_pir=up pid_pir=") >= 2 && count(L, " restarts_pir=1 ") > 2);
    CHECK(count(L, " restarts_hcsr04=0 mode=both") >= 2);
    /* restarted, not yet "hello": a pid but not up */
    CHECK(count(L, " proc_pir=starting pid_pir=0 ") == 0);
    /* down only between the exit and the restart */
    const char *d = strstr(L, " proc_pir=down");
    const char *e = strstr(L, "event=process_exit name=pir");
    const char *u = e ? strstr(e, "event=process_up name=pir") : NULL;
    CHECK(d && e && u && e < d && d < u);
    CHECK(u && strstr(u, " proc_pir=down") == NULL);
    free_multi(&r);

    /* A PIR process that never says hello: it exists (pid) but is not up,
     * until the supervisor gives up on it (no_hello). */
    hb_every_ms = 100;
    run_multi_mon(&r, "silent", "emit", RANGE_ON_MOTION, 1200, NULL, true);
    hb_every_ms = 0;
    L = r.log_text;
    CHECK(L && count(L, " proc_pir=starting pid_pir=") >= 2);
    CHECK(count(L, " proc_pir=starting pid_pir=0 ") == 0 && count(L, " proc_pir=up ") == 0);
    CHECK(count(L, " mode=starting") >= 1); /* before the startup grace ends */
    free_multi(&r);

    /* --range=off: no hcsr04 process, so no hcsr04 fields. */
    hb_every_ms = 100;
    run_multi_mon(&r, "emit", "emit", RANGE_OFF, 500, NULL, true);
    hb_every_ms = 0;
    L = r.log_text;
    CHECK(L && count(L, "event=heartbeat") >= 3 && count(L, "proc_hcsr04") == 0 &&
          count(L, " proc_pir=up ") == count(L, "event=heartbeat"));
    free_multi(&r);
}

static void test_multi_pir_never_up(void)
{
    /* PIR line busy all run: after the startup grace (300 ms), distance-only,
     * and the HC-SR04 is told to range continuously although no motion was
     * ever reported (normally ranging is gated on motion). */
    multi_result r;
    run_multi(&r, "gpio_busy", "emit", RANGE_ON_MOTION, 1500, NULL);
    const char *L = r.log_text;
    CHECK(L && count(L, "event=degraded mode=distance_only pir=down hcsr04=up") == 1);
    CHECK(count(L, "event=process_up name=pir") == 0);
    CHECK(r.h.motion == 0 && r.h.threats == 0); /* no fusion without the PIR */
    CHECK(r.h.distance >= 8);                   /* ~1.2 s at 100 ms */
    free_multi(&r);
}

static void test_multi_hcsr04_down(void)
{
    multi_result r;
    run_multi(&r, "emit", "gpio_busy", RANGE_ON_MOTION, 1500, NULL);
    const char *L = r.log_text;
    CHECK(L && count(L, "name=hcsr04") >= 2);
    CHECK(count(L, "reason=exit:3(gpio_unavailable)") >= 2); /* retried with backoff */
    CHECK(count(L, "event=degraded mode=motion_only pir=up hcsr04=down") == 1);
    CHECK(count(L, "event=restored") == 0);
    CHECK(r.h.motion == 1 && r.h.distance == 0 && r.h.threats == 0);
    free_multi(&r);
}

static void test_multi_hcsr04_no_echo(void)
{
    /* The HC-SR04 process is fine but the sensor answers nothing (unplugged):
     * the monitor's hcsr04 fault (3 timeouts here) switches to motion-only. */
    multi_result r;
    run_multi_mon(&r, "emit", "noecho", RANGE_ON_MOTION, 1500, NULL, true);
    const char *L = r.log_text;
    CHECK(L && count(L, "event=sensor_fault sensor=hcsr04") == 1);
    CHECK(count(L, "event=degraded mode=motion_only pir=up hcsr04=fault") == 1);
    CHECK(count(L, "process_exit") == 0);
    const char *f = L ? strstr(L, "event=sensor_fault") : NULL;
    const char *g = L ? strstr(L, "event=degraded") : NULL;
    CHECK(f && g && f < g);
    free_multi(&r);
}

static void test_multi_hang_and_none(void)
{
    multi_result r;
    run_multi(&r, "hang", "hang", RANGE_ALWAYS, 1500, NULL);
    const char *L = r.log_text;
    CHECK(L && count(L, "event=process_exit name=pir") >= 1);
    CHECK(count(L, "event=process_exit name=hcsr04") >= 1);
    CHECK(count(L, "reason=hung") >= 2);
    /* Each cycle: hello (up: restored) -> silence -> killed (degraded again). */
    CHECK(count(L, "event=degraded mode=none") >= 1);
    /* ...so the two alternate; the run may end on either. */
    int deg = count(L, "event=degraded mode=none"), res = count(L, "event=restored mode=both");
    CHECK(res >= 1 && (deg == res || deg == res + 1));
    free_multi(&r);
}

static void test_multi_range_off(void)
{
    multi_result r;
    run_multi(&r, "emit", "emit", RANGE_OFF, 800, NULL);
    CHECK(r.log_text && count(r.log_text, "name=hcsr04") == 0); /* not started */
    CHECK(r.h.motion == 1 && r.h.distance == 0);
    free_multi(&r);
}

static void test_multi_stop_flag(void)
{
    multi_result r;
    static volatile sig_atomic_t stop = 1; /* already set: returns at once */
    uint64_t t = now_ns();
    run_multi(&r, "emit", "emit", RANGE_ON_MOTION, 0, &stop);
    CHECK(now_ns() - t < 2 * S_NS);
    free_multi(&r);
}

int main(void)
{
    test_multi_liveness();
    test_backoff();
    test_child_emit_and_stop();
    test_child_crash_backoff();
    test_child_killed();
    test_child_hang();
    test_child_silent();
    test_child_gpio_busy();
    test_child_exec_fails();
    test_multi_normal();
    test_multi_pir_crash_recovers();
    test_multi_pir_never_up();
    test_multi_hcsr04_down();
    test_multi_hcsr04_no_echo();
    test_multi_hang_and_none();
    test_multi_range_off();
    test_multi_stop_flag();
    TEST_DONE("test_supervise");
}
