/* crop_guard: PIR + HC-SR04 crop-threat monitor. */
#include "csv_store.h"
#include "gpio_backend.h"
#include "guard_multi.h"
#include "hcsr04.h"
#include "investigate.h"
#include "investigator.h"
#include "mono_clock.h"
#include "monitor.h"
#include "pipeline.h"
#include "procstat.h"
#include "runlog.h"

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#define DEFAULT_CHIP "/dev/gpiochip0"
#define DEFAULT_OUT  "data/events.csv"
#define DEFAULT_INV_OUT "data/investigations.csv"
#define DEFAULT_INV_LOG_DIR "data/investigations"
#define DEFAULT_LOG "data/system.log"
#define DEFAULT_RESOURCES "data/resources.csv"
#define DEFAULT_PID_FILE "data/crop_guard.pids"

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
    (void)sig;
    stop_requested = 1;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s [options]\n"
            "  --mode=irq|poll     input mechanism (default irq)\n"
            "  --poll-us=N         poll mode sampling interval in µs (default 1000)\n"
            "  --debounce-ms=N     PIR stability window in ms (default 0 = off)\n"
            "  --duration-s=N      stop after N seconds (default 0 = until Ctrl-C)\n"
            "  --range=motion|always|off\n"
            "                      when to range with the HC-SR04 (default motion:\n"
            "                      only while the PIR reports motion)\n"
            "  --range-ms=N        HC-SR04 trigger period in ms (>= 60, default 100)\n"
            "  --alert-cm=N        store a threat event when motion and an echo closer\n"
            "                      than N cm coincide (default 200; 0 = off)\n"
            "  --out=PATH          CSV file to append to (default " DEFAULT_OUT ")\n"
            "  --chip=PATH         GPIO chip (default " DEFAULT_CHIP ")\n"
            "  --pir-pin=N         BCM line used as the PIR input (default 26; the\n"
            "                      latency benchmark uses the GPIO6 loopback)\n"
            "  --quiet             do not print events to stdout\n"
            "  --probe             open the GPIO lines, print PIR/ECHO levels, and exit\n"
            "investigation (off unless --investigate):\n"
            "  --investigate       when the PIR reports motion AND --confirm consecutive\n"
            "                      echoes lie in [--min-cm, --alert-cm], record a clip and\n"
            "                      classify it in a child process (crop_investigate);\n"
            "                      one row per investigation in --inv-out\n"
            "  --min-cm=N          lower distance bound (default 20)\n"
            "  --confirm=N         consecutive in-band echoes required (default 2)\n"
            "  --cooldown-s=N      pause after an investigation (default 30)\n"
            "  --clip-s=N          clip length (default 3)\n"
            "  --inv-out=PATH      results CSV (default " DEFAULT_INV_OUT ");\n"
            "                      worker logs go to " DEFAULT_INV_LOG_DIR "/\n"
            "  --worker=PATH       worker program (default: crop_investigate next to\n"
            "                      this program)\n"
            "  --frames=keep|delete  keep the extracted frames after classification\n"
            "                      (default) or delete them (the video is kept)\n"
            "system log (always on):\n"
            "  --log=PATH          startup, heartbeat, investigations, sensor faults and\n"
            "                      recoveries, errors, shutdown (default " DEFAULT_LOG ")\n"
            "  --heartbeat-s=N     heartbeat interval, 1-3600 (default 3600)\n"
            "  --fault-echoes=N    HC-SR04 fault after N readings in a row without a\n"
            "                      valid echo (default 10)\n"
            "  --pir-stuck-s=N     PIR fault if motion is held N s (default 600)\n"
            "  --data-dir=PATH     file system watched for free space (default data)\n"
            "  --min-free-mb=N     below N MiB free: storage_low fault, investigations\n"
            "                      skipped until space is back (default 1024; 0 = off)\n"
            "processes and resources:\n"
            "  --arch=multi|single multi (default): the PIR and the HC-SR04 run in their own\n"
            "                      supervised processes (crop_sensor), restarted with backoff\n"
            "                      if they exit or hang; single: one process (as before; the\n"
            "                      latency benchmark uses it)\n"
            "  --sensor-bin=PATH   sensor program (default: crop_sensor next to this program)\n"
            "  --resource-s=N      record RSS and CPU of every process each N s, 1-3600\n"
            "                      (default 60) to " DEFAULT_RESOURCES "\n"
            "  --resources=PATH    resource CSV (default " DEFAULT_RESOURCES ")\n"
            "  --pid-file=PATH     current pids, for tools/inject.sh (multi only; default\n"
            "                      " DEFAULT_PID_FILE ")\n",
            prog);
}

static int probe(const char *chip, bool use_edges)
{
    gpio_backend *b = gpio_libgpiod_open(chip, PIN_PIR, use_edges);
    if (!b) {
        fprintf(stderr, "probe: could not open GPIO lines on %s\n", chip);
        return 1;
    }
    printf("backend=%s PIR(GPIO%d)=%d ECHO(GPIO%d)=%d TRIG(GPIO%d)=output\n", b->name,
           PIN_PIR, b->read(b, PIN_PIR), PIN_ECHO, b->read(b, PIN_ECHO), PIN_TRIG);
    b->close(b);
    return 0;
}

/* Parses "--name=<unsigned>" into *out. Returns false if arg is not that option. */
static bool parse_u64_opt(const char *arg, const char *name, uint64_t *out, bool *bad)
{
    size_t len = strlen(name);
    if (strncmp(arg, name, len) != 0 || arg[len] != '=')
        return false;
    const char *val = arg + len + 1;
    char *end;
    errno = 0;
    unsigned long long v = strtoull(val, &end, 10);
    if (*val == '\0' || *val == '-' || *end != '\0' || errno)
        *bad = true;
    *out = v;
    return true;
}

static uint64_t tv_diff_us(struct timeval a, struct timeval b)
{
    return (uint64_t)((a.tv_sec - b.tv_sec) * 1000000 + (a.tv_usec - b.tv_usec));
}

/* A helper program in the same directory as this one (crop_investigate,
 * crop_sensor); just the name (PATH search) if that cannot be found out. */
static void sibling_program(char *buf, size_t n, const char *name)
{
    ssize_t len = readlink("/proc/self/exe", buf, n - 1);
    if (len <= 0) {
        snprintf(buf, n, "%s", name);
        return;
    }
    buf[len] = '\0';
    char *slash = strrchr(buf, '/');
    size_t dir = slash ? (size_t)(slash - buf) + 1 : 0;
    if (dir + strlen(name) + 1 > n)
        snprintf(buf, n, "%s", name);
    else
        memcpy(buf + dir, name, strlen(name) + 1);
}

/* Creates the parent directory of path if it has one (one level only). */
static void ensure_parent_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (!slash || slash == path)
        return;
    char dir[512];
    size_t len = (size_t)(slash - path);
    if (len >= sizeof dir)
        return;
    memcpy(dir, path, len);
    dir[len] = '\0';
    if (mkdir(dir, 0755) < 0 && errno != EEXIST)
        perror(dir);
}

/* ---------- system log glue ---------- */

/* Pipeline hooks: the monitor sees every event and tick; the investigation
 * session (if any) runs after it. */
typedef struct {
    monitor              *mon;
    inv_session          *inv;   /* NULL without --investigate */
    const pipeline_stats *stats; /* the running pipeline's counters */
    resmon               *res;   /* NULL if the resource CSV could not be opened */
    const mono_clock     *clk;
} app_ctx;

static void app_on_event(void *ctx, const event_record *r)
{
    app_ctx *a = ctx;
    mon_on_event(a->mon, r);
    if (a->inv)
        inv_session_on_event(a->inv, r);
}

static void app_on_tick(void *ctx, uint64_t now_ns)
{
    app_ctx *a = ctx;
    /* Resources first, so a heartbeat due on the same tick reports the fresh
     * sample (rss_age_s_* = 0) rather than the previous one. */
    if (a->res) {
        if (a->inv && inv_runner_busy(&a->inv->run))
            resmon_track(a->res, "worker", a->inv->run.pid);
        else
            resmon_untrack(a->res, "worker");
        struct timespec w;
        a->clk->wall(a->clk->ctx, &w);
        resmon_poll(a->res, now_ns, w, false);
    }
    mon_on_tick(a->mon, now_ns);
    mon_on_store_stats(a->mon, a->stats->events, a->stats->store_errors, now_ns);
    if (a->inv)
        inv_session_on_tick(a->inv, now_ns);
}

/* Investigations pause while the disk is nearly full (monitor's disk fault). */
static bool inv_suspended(void *ctx)
{
    return mon_disk_low(ctx);
}

static void inv_skipped(void *ctx, const inv_trigger *t)
{
    monitor *m = ctx;
    runlog_line ln;
    struct timespec w;
    m->clk->wall(m->clk->ctx, &w);
    runlog_begin(&ln, w, "warn", "investigation_skipped");
    runlog_str(&ln, "reason", "storage_low");
    runlog_str(&ln, "trigger", inv_mode_name(t->mode));
    if (t->distance_cm >= 0)
        runlog_dbl(&ln, "distance_cm", t->distance_cm, 2);
    runlog_u64(&ln, "free_mb", m->disk_free_mb);
    runlog_commit(m->log, &ln);
}

/* Process liveness in each heartbeat (slice 4). */
static multi_state ms; /* the multi-process runtime's state (--arch=multi) */
static bool hb_with_hc;

static void hb_liveness_multi(void *ctx, runlog_line *ln)
{
    (void)ctx;
    multi_put_liveness(&ms, hb_with_hc, ln);
}

static void hb_liveness_single(void *ctx, runlog_line *ln)
{
    (void)ctx;
    runlog_str(ln, "proc_crop_guard", "up");
    runlog_i64(ln, "pid_crop_guard", (int64_t)getpid());
}

static void on_inv_done(void *ctx, const inv_row *row, bool stored)
{
    mon_on_investigation(ctx, row, stored);
}

static void log_msg(runlog *l, const mono_clock *clk, const char *level, const char *event,
                    const char *component, const char *msg, int err)
{
    runlog_line ln;
    struct timespec w;
    clk->wall(clk->ctx, &w);
    runlog_begin(&ln, w, level, event);
    runlog_str(&ln, "component", component);
    runlog_str(&ln, "msg", msg);
    if (err)
        runlog_str(&ln, "errno", strerror(err));
    runlog_commit(l, &ln);
}

/* Writes the shutdown line and closes the log. Returns 1 (for error exits). */
static int log_shutdown(runlog *l, const mono_clock *clk, const char *reason,
                        const pipeline_stats *st, const monitor *mon)
{
    runlog_line ln;
    struct timespec w;
    clk->wall(clk->ctx, &w);
    runlog_begin(&ln, w, strcmp(reason, "error") == 0 ? "error" : "info", "shutdown");
    runlog_str(&ln, "reason", reason);
    if (mon) {
        runlog_u64(&ln, "uptime_s", (clk->now(clk->ctx) - mon->start_ns) / 1000000000ULL);
        char faults[64];
        mon_active_faults(mon, faults, sizeof faults);
        runlog_str(&ln, "faults", faults);
    }
    if (st) {
        runlog_u64(&ln, "run_events", st->events);
        runlog_u64(&ln, "run_pir_edges", st->pir_edges);
        runlog_u64(&ln, "run_ranges", st->ranges);
        runlog_u64(&ln, "run_range_timeouts", st->range_timeouts);
        runlog_u64(&ln, "run_threats", st->threats);
        runlog_u64(&ln, "run_store_errors", st->store_errors);
    }
    if (mon)
        mon_put_counts(&ln, &mon->total, "total_");
    runlog_commit(l, &ln);
    runlog_close(l);
    return 1;
}

int main(int argc, char **argv)
{
    const char *chip = DEFAULT_CHIP;
    const char *out = DEFAULT_OUT;
    bool do_probe = false;
    uint64_t poll_us = 1000, debounce_ms = 0, duration_s = 0, range_ms = 100, alert_cm = 200;
    uint64_t pir_pin = PIN_PIR;
    bool investigate = false;
    uint64_t min_cm = 20, confirm = 2, cooldown_s = 30, clip_s = 3;
    const char *inv_out = DEFAULT_INV_OUT, *worker = NULL;
    const char *log_path = DEFAULT_LOG;
    const char *res_path = DEFAULT_RESOURCES, *pid_file = DEFAULT_PID_FILE, *sensor_bin = NULL;
    bool multi = true;
    uint64_t resource_s = 60;
    const char *data_dir = "data";
    uint64_t min_free_mb = 1024;
    bool delete_frames = false;
    uint64_t heartbeat_s = 3600, fault_echoes = 10, pir_stuck_s = 600;
    pipeline_config cfg = {.mode = PIPE_IRQ, .range = RANGE_ON_MOTION, .print_events = true};

    for (int i = 1; i < argc; i++) {
        bool bad = false;
        if (strcmp(argv[i], "--mode=irq") == 0)
            cfg.mode = PIPE_IRQ;
        else if (strcmp(argv[i], "--mode=poll") == 0)
            cfg.mode = PIPE_POLL;
        else if (strncmp(argv[i], "--chip=", 7) == 0)
            chip = argv[i] + 7;
        else if (strncmp(argv[i], "--out=", 6) == 0)
            out = argv[i] + 6;
        else if (strcmp(argv[i], "--probe") == 0)
            do_probe = true;
        else if (strcmp(argv[i], "--range=motion") == 0)
            cfg.range = RANGE_ON_MOTION;
        else if (strcmp(argv[i], "--range=always") == 0)
            cfg.range = RANGE_ALWAYS;
        else if (strcmp(argv[i], "--range=off") == 0)
            cfg.range = RANGE_OFF;
        else if (strcmp(argv[i], "--quiet") == 0)
            cfg.print_events = false;
        else if (strcmp(argv[i], "--investigate") == 0)
            investigate = true;
        else if (strncmp(argv[i], "--inv-out=", 10) == 0 && argv[i][10])
            inv_out = argv[i] + 10;
        else if (strncmp(argv[i], "--worker=", 9) == 0 && argv[i][9])
            worker = argv[i] + 9;
        else if (strncmp(argv[i], "--log=", 6) == 0 && argv[i][6])
            log_path = argv[i] + 6;
        else if (strcmp(argv[i], "--frames=keep") == 0)
            delete_frames = false;
        else if (strcmp(argv[i], "--frames=delete") == 0)
            delete_frames = true;
        else if (strncmp(argv[i], "--data-dir=", 11) == 0 && argv[i][11])
            data_dir = argv[i] + 11;
        else if (strcmp(argv[i], "--arch=multi") == 0)
            multi = true;
        else if (strcmp(argv[i], "--arch=single") == 0)
            multi = false;
        else if (strncmp(argv[i], "--sensor-bin=", 13) == 0 && argv[i][13])
            sensor_bin = argv[i] + 13;
        else if (strncmp(argv[i], "--resources=", 12) == 0 && argv[i][12])
            res_path = argv[i] + 12;
        else if (strncmp(argv[i], "--pid-file=", 11) == 0 && argv[i][11])
            pid_file = argv[i] + 11;
        else if (parse_u64_opt(argv[i], "--poll-us", &poll_us, &bad) ||
                 parse_u64_opt(argv[i], "--debounce-ms", &debounce_ms, &bad) ||
                 parse_u64_opt(argv[i], "--duration-s", &duration_s, &bad) ||
                 parse_u64_opt(argv[i], "--range-ms", &range_ms, &bad) ||
                 parse_u64_opt(argv[i], "--alert-cm", &alert_cm, &bad) ||
                 parse_u64_opt(argv[i], "--pir-pin", &pir_pin, &bad) ||
                 parse_u64_opt(argv[i], "--min-cm", &min_cm, &bad) ||
                 parse_u64_opt(argv[i], "--confirm", &confirm, &bad) ||
                 parse_u64_opt(argv[i], "--cooldown-s", &cooldown_s, &bad) ||
                 parse_u64_opt(argv[i], "--clip-s", &clip_s, &bad) ||
                 parse_u64_opt(argv[i], "--heartbeat-s", &heartbeat_s, &bad) ||
                 parse_u64_opt(argv[i], "--fault-echoes", &fault_echoes, &bad) ||
                 parse_u64_opt(argv[i], "--pir-stuck-s", &pir_stuck_s, &bad) ||
                 parse_u64_opt(argv[i], "--resource-s", &resource_s, &bad) ||
                 parse_u64_opt(argv[i], "--min-free-mb", &min_free_mb, &bad)) {
            if (bad) {
                fprintf(stderr, "invalid number in %s\n", argv[i]);
                return 2;
            }
        } else {
            usage(argv[0]);
            return 2;
        }
    }
    if (pir_pin == 0 || pir_pin > 53 || pir_pin == PIN_ECHO || pir_pin == PIN_TRIG) {
        fprintf(stderr, "--pir-pin must be a free BCM line (1-53, not ECHO/TRIG)\n");
        return 2;
    }
    if (poll_us == 0) {
        fprintf(stderr, "--poll-us must be > 0\n");
        return 2;
    }
    if (range_ms * 1000000 < HCSR04_MIN_INTERVAL_NS) {
        fprintf(stderr, "--range-ms must be >= %llu (HC-SR04 cycle time)\n",
                HCSR04_MIN_INTERVAL_NS / 1000000);
        return 2;
    }

    if (heartbeat_s == 0 || heartbeat_s > 3600 || fault_echoes == 0 || fault_echoes > 1000 ||
        pir_stuck_s == 0 || pir_stuck_s > 86400) {
        fprintf(stderr, "need heartbeat-s 1-3600, fault-echoes 1-1000, pir-stuck-s 1-86400\n");
        return 2;
    }
    if (resource_s == 0 || resource_s > 3600) {
        fprintf(stderr, "--resource-s must be 1-3600\n");
        return 2;
    }

    if (investigate) {
        if (cfg.range == RANGE_OFF || alert_cm == 0) {
            fprintf(stderr, "--investigate needs ranging (--range=motion|always) and --alert-cm > 0\n");
            return 2;
        }
        if (min_cm > alert_cm || confirm == 0 || confirm > 50 || clip_s == 0 || clip_s > 60 ||
            cooldown_s > 86400) {
            fprintf(stderr, "--investigate: need min-cm <= alert-cm, confirm 1-50, clip-s 1-60, "
                            "cooldown-s <= 86400\n");
            return 2;
        }
    }

    if (do_probe)
        return probe(chip, cfg.mode == PIPE_IRQ);

    cfg.poll_interval_ns = poll_us * 1000;
    cfg.debounce_ns = debounce_ms * 1000000;
    cfg.duration_ns = duration_s * 1000000000;
    cfg.range_interval_ns = range_ms * 1000000;
    cfg.alert_cm = (double)alert_cm;
    cfg.pir_pin = (unsigned int)pir_pin;

    /* No SA_RESTART: a signal must interrupt the blocking wait or sleep so the
     * loop notices stop_requested promptly. */
    struct sigaction sa = {.sa_handler = on_signal};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    /* Writing to a sensor process that just died must fail with EPIPE (the
     * supervisor then sees the exit), not kill crop_guard. */
    signal(SIGPIPE, SIG_IGN);

    /* The system log comes first, so every later failure is recorded. */
    ensure_parent_dir(log_path);
    static runlog slog;
    if (runlog_open(&slog, log_path) < 0) {
        perror(log_path);
        return 1;
    }
    mono_clock clk = mono_clock_real();

    /* Cumulative counts continue from what the files already hold. */
    mon_counts restored = {0};
    if (mon_count_file(&restored, out, false) < 0 ||
        (investigate && mon_count_file(&restored, inv_out, true) < 0))
        log_msg(&slog, &clk, "warn", "error", "storage", "could not read existing data for counts",
                errno);

    ensure_parent_dir(out);
    csv_store store;
    if (csv_store_open(&store, out) < 0) {
        int e = errno;
        perror(out);
        log_msg(&slog, &clk, "error", "error", "storage", out, e);
        return log_shutdown(&slog, &clk, "error", NULL, NULL);
    }

    /* multi: the sensor processes open their own lines. */
    gpio_backend *b = multi ? NULL : gpio_libgpiod_open(chip, cfg.pir_pin, cfg.mode == PIPE_IRQ);
    if (!multi && !b) {
        fprintf(stderr, "could not open GPIO lines on %s\n", chip);
        log_msg(&slog, &clk, "error", "error", "gpio", "could not open GPIO lines", 0);
        csv_store_close(&store);
        return log_shutdown(&slog, &clk, "error", NULL, NULL);
    }

    static monitor mon;
    mon_params mp;
    mon_params_default(&mp);
    mp.heartbeat_ns = heartbeat_s * 1000000000ULL;
    mp.fault_echoes = (unsigned)fault_echoes;
    mp.pir_stuck_ns = pir_stuck_s * 1000000000ULL;
    if (min_free_mb > 0) {
        mp.disk_dir = data_dir;
        mp.min_free_mb = min_free_mb;
    }
    mon_init(&mon, &mp, &slog, &clk, &restored, clk.now(clk.ctx));
    hb_with_hc = cfg.range != RANGE_OFF;
    mon.hb_extra = multi ? hb_liveness_multi : hb_liveness_single;

    pipeline_stats stats = {0};
    static resmon res;
    ensure_parent_dir(res_path);
    bool have_res = resmon_open(&res, res_path, resource_s * 1000000000ULL, clk.now(clk.ctx)) == 0;
    if (!have_res) {
        int e = errno;
        perror(res_path);
        log_msg(&slog, &clk, "warn", "error", "resources", res_path, e);
    } else {
        resmon_track(&res, "crop_guard", getpid());
        mon.res = &res;
    }

    static app_ctx app;
    app = (app_ctx){.mon = &mon, .stats = &stats, .res = have_res ? &res : NULL, .clk = &clk};

    static inv_session ic; /* static: large, and lives for the whole run */
    char worker_buf[512];
    if (investigate) {
        if (!worker) {
            sibling_program(worker_buf, sizeof worker_buf, "crop_investigate");
            worker = worker_buf;
        }
        inv_params ip;
        inv_params_default(&ip);
        ip.min_cm = (double)min_cm;
        ip.alert_cm = (double)alert_cm;
        ip.confirm = (unsigned)confirm;
        ip.cooldown_ns = cooldown_s * 1000000000ULL;
        ensure_parent_dir(inv_out);
        if (mkdir(DEFAULT_INV_LOG_DIR, 0755) < 0 && errno != EEXIST)
            perror(DEFAULT_INV_LOG_DIR);
        inv_runner_config rc = {
            .worker = worker,
            .out_csv = inv_out,
            .log_dir = DEFAULT_INV_LOG_DIR,
            .clip_s = (unsigned)clip_s,
            .timeout_ns = (clip_s + 60) * 1000000000ULL,
            .grace_ns = 3000000000ULL,
            .clk = &clk,
            .on_done = on_inv_done,
            .on_done_ctx = &mon,
            .extra_args = {delete_frames ? "--frames=delete" : "--frames=keep", NULL},
        };
        int orc = inv_session_open(&ic, &ip, &rc);
        if (orc != 0) {
            int e = errno;
            const char *why = orc == INV_OPEN_OLD_FORMAT
                                  ? "results file has an older format (no event_id column); "
                                    "move it aside or use --inv-out"
                                  : inv_out;
            fprintf(stderr, "crop_guard: %s: %s\n", inv_out,
                    orc == INV_OPEN_OLD_FORMAT ? why : strerror(e));
            log_msg(&slog, &clk, "error", "error", "storage", why,
                    orc == INV_OPEN_OLD_FORMAT ? 0 : e);
            if (b)
                b->close(b);
            csv_store_close(&store);
            resmon_close(&res);
            return log_shutdown(&slog, &clk, "error", NULL, &mon);
        }
        app.inv = &ic;
        ic.suspended = inv_suspended;
        ic.on_skip = inv_skipped;
        ic.suspend_ctx = &mon;
        fprintf(stderr,
                "crop_guard: investigate: motion + %" PRIu64 " echo(es) in [%" PRIu64 ", %" PRIu64
                "] cm -> %s --clip-s=%" PRIu64 "; cooldown %" PRIu64 " s; results %s\n",
                confirm, min_cm, alert_cm, worker, clip_s, cooldown_s, inv_out);
    }
    cfg.hooks = (pipeline_hooks){.on_event = app_on_event, .on_tick = app_on_tick, .ctx = &app};

    static const char *const range_names[] = {"off", "always", "motion"};
    char sensor_buf[512];
    if (multi && !sensor_bin) {
        sibling_program(sensor_buf, sizeof sensor_buf, "crop_sensor");
        sensor_bin = sensor_buf;
    }
    const char *backend = multi ? "processes" : b->name;
    fprintf(stderr,
            "crop_guard: arch=%s mode=%s backend=%s range=%s alert_cm=%" PRIu64
            " out=%s log=%s resources=%s%s\n",
            multi ? "multi" : "single", pipeline_mode_name(cfg.mode), backend,
            range_names[cfg.range], alert_cm, out, log_path, have_res ? res_path : "off",
            cfg.duration_ns ? "" : " (Ctrl-C to stop)");
    {
        runlog_line ln;
        struct timespec w;
        clk.wall(clk.ctx, &w);
        runlog_begin(&ln, w, "info", "startup");
        runlog_i64(&ln, "pid", (int64_t)getpid());
        runlog_str(&ln, "arch", multi ? "multi" : "single");
        runlog_str(&ln, "mode", pipeline_mode_name(cfg.mode));
        runlog_str(&ln, "backend", backend);
        if (multi)
            runlog_str(&ln, "sensor_bin", sensor_bin);
        runlog_u64(&ln, "resource_s", resource_s);
        if (mp.disk_dir) {
            runlog_str(&ln, "data_dir", data_dir);
            if (mon.disk_known)
                runlog_u64(&ln, "disk_free_mb", mon.disk_free_mb);
            else
                runlog_str(&ln, "disk_free_mb", "unknown");
            runlog_u64(&ln, "min_free_mb", min_free_mb);
        }
        runlog_str(&ln, "range", range_names[cfg.range]);
        runlog_u64(&ln, "alert_cm", alert_cm);
        runlog_str(&ln, "investigate", investigate ? "yes" : "no");
        if (investigate) {
            runlog_u64(&ln, "min_cm", min_cm);
            runlog_u64(&ln, "confirm", confirm);
            runlog_u64(&ln, "cooldown_s", cooldown_s);
            runlog_u64(&ln, "next_event_id", ic.run.next_event_id);
            runlog_str(&ln, "frames", delete_frames ? "delete" : "keep");
            runlog_str(&ln, "inv_out", inv_out);
        }
        runlog_u64(&ln, "duration_s", duration_s);
        runlog_u64(&ln, "heartbeat_s", heartbeat_s);
        runlog_str(&ln, "out", out);
        mon_put_counts(&ln, &restored, "total_");
        runlog_commit(&slog, &ln);
    }

    struct rusage ru0, ru1;
    getrusage(RUSAGE_SELF, &ru0);
    uint64_t t0 = clk.now(clk.ctx);
    int rc;
    if (multi) {
        multi_config mc = {
            .sensor_bin = sensor_bin,
            .chip = chip,
            .mode = cfg.mode,
            .pir_pin = cfg.pir_pin,
            .poll_us = poll_us,
            .debounce_ms = debounce_ms,
            .range_ms = range_ms,
            .range = cfg.range,
            .alert_cm = cfg.alert_cm,
            .duration_ns = cfg.duration_ns,
            .print_events = cfg.print_events,
            .pid_file = pid_file,
        };
        sup_params_default(&mc.sup);
        ensure_parent_dir(pid_file);
        multi_deps md = {
            .store = &store,
            .clk = &clk,
            .hooks = cfg.hooks,
            .log = &slog,
            .res = app.res,
            .mon = &mon,
            .inv = app.inv,
        };
        rc = multi_run(&mc, &md, &stop_requested, &stats, &ms);
        if (ms.bad_lines || ms.foreign_events) {
            runlog_line ln;
            struct timespec w;
            clk.wall(clk.ctx, &w);
            runlog_begin(&ln, w, "warn", "ipc_errors");
            runlog_u64(&ln, "bad_lines", ms.bad_lines);
            runlog_u64(&ln, "foreign_events", ms.foreign_events);
            runlog_commit(&slog, &ln);
        }
    } else {
        rc = pipeline_run(&cfg, b, &clk, &store, &stop_requested, &stats);
    }
    uint64_t wall_us = (clk.now(clk.ctx) - t0) / 1000;
    getrusage(RUSAGE_SELF, &ru1);
    if (rc != 0)
        log_msg(&slog, &clk, "error", "error", "gpio", "GPIO read/write/wait failed; stopping",
                0);

    if (investigate) {
        /* Duration over: let a running investigation finish. Ctrl-C/SIGTERM:
         * interrupt it. Either way the worker is reaped and its row written. */
        if (inv_runner_busy(&ic.run))
            fprintf(stderr, "crop_guard: %s running investigation %s\n",
                    stop_requested ? "interrupting" : "waiting for", ic.run.id);
        inv_runner_finish(&ic.run, &stop_requested);
        inv_runner_close(&ic.run);
        fprintf(stderr,
                "crop_guard: investigations started=%" PRIu64 " finished=%" PRIu64
                " spawn_errors=%" PRIu64 " write_errors=%" PRIu64 "\n",
                ic.run.stats.started, ic.run.stats.finished, ic.run.stats.spawn_errors,
                ic.run.stats.write_errors);
    }
    mon_on_store_stats(&mon, stats.events, stats.store_errors, clk.now(clk.ctx));
    if (have_res) {
        /* A last sample of this process, so short runs have a row too. */
        resmon_untrack(&res, "worker");
        struct timespec w;
        clk.wall(clk.ctx, &w);
        resmon_poll(&res, clk.now(clk.ctx), w, true);
        resmon_close(&res);
    }

    if (b)
        b->close(b);
    csv_store_close(&store);

    fprintf(stderr,
            "crop_guard: stopped. events=%" PRIu64 " pir_edges=%" PRIu64 " samples=%" PRIu64
            " overruns=%" PRIu64 " ranges=%" PRIu64 " range_timeouts=%" PRIu64 " threats=%" PRIu64
            " echo_edges=%" PRIu64 " echo_samples=%" PRIu64 " store_errors=%" PRIu64 "\n",
            stats.events, stats.pir_edges, stats.samples, stats.overruns, stats.ranges,
            stats.range_timeouts, stats.threats, stats.echo_edges, stats.echo_samples, stats.store_errors);
    /* CPU time spent in the pipeline run only (setup excluded). */
    uint64_t user_us = tv_diff_us(ru1.ru_utime, ru0.ru_utime);
    uint64_t sys_us = tv_diff_us(ru1.ru_stime, ru0.ru_stime);
    fprintf(stderr,
            "crop_guard: cpu user_us=%" PRIu64 " sys_us=%" PRIu64 " wall_us=%" PRIu64
            " cpu_pct=%.3f\n",
            user_us, sys_us, wall_us,
            wall_us ? 100.0 * (double)(user_us + sys_us) / (double)wall_us : 0.0);
    bool inv_ok = !investigate || ic.run.stats.write_errors == 0;
    int status = (rc == 0 && stats.store_errors == 0 && inv_ok) ? 0 : 1;
    log_shutdown(&slog, &clk, rc != 0 ? "error" : stop_requested ? "signal" : "duration", &stats,
                 &mon);
    if (slog.write_errors)
        status = 1;
    return status;
}
