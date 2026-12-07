/* crop_guard: PIR + HC-SR04 crop-threat monitor. */
#include "csv_store.h"
#include "gpio_backend.h"
#include "hcsr04.h"
#include "investigate.h"
#include "investigator.h"
#include "mono_clock.h"
#include "pipeline.h"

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
            "                      this program)\n",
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

/* Default worker: crop_investigate in the same directory as this program. */
static void default_worker(char *buf, size_t n)
{
    ssize_t len = readlink("/proc/self/exe", buf, n - 1);
    if (len <= 0) {
        snprintf(buf, n, "crop_investigate");
        return;
    }
    buf[len] = '\0';
    char *slash = strrchr(buf, '/');
    size_t dir = slash ? (size_t)(slash - buf) + 1 : 0;
    if (dir + sizeof "crop_investigate" > n)
        snprintf(buf, n, "crop_investigate");
    else
        memcpy(buf + dir, "crop_investigate", sizeof "crop_investigate");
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
        else if (parse_u64_opt(argv[i], "--poll-us", &poll_us, &bad) ||
                 parse_u64_opt(argv[i], "--debounce-ms", &debounce_ms, &bad) ||
                 parse_u64_opt(argv[i], "--duration-s", &duration_s, &bad) ||
                 parse_u64_opt(argv[i], "--range-ms", &range_ms, &bad) ||
                 parse_u64_opt(argv[i], "--alert-cm", &alert_cm, &bad) ||
                 parse_u64_opt(argv[i], "--pir-pin", &pir_pin, &bad) ||
                 parse_u64_opt(argv[i], "--min-cm", &min_cm, &bad) ||
                 parse_u64_opt(argv[i], "--confirm", &confirm, &bad) ||
                 parse_u64_opt(argv[i], "--cooldown-s", &cooldown_s, &bad) ||
                 parse_u64_opt(argv[i], "--clip-s", &clip_s, &bad)) {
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

    ensure_parent_dir(out);
    csv_store store;
    if (csv_store_open(&store, out) < 0) {
        perror(out);
        return 1;
    }

    gpio_backend *b = gpio_libgpiod_open(chip, cfg.pir_pin, cfg.mode == PIPE_IRQ);
    if (!b) {
        fprintf(stderr, "could not open GPIO lines on %s\n", chip);
        csv_store_close(&store);
        return 1;
    }

    mono_clock clk = mono_clock_real();

    static inv_session ic; /* static: large, and lives for the whole run */
    char worker_buf[512];
    if (investigate) {
        if (!worker) {
            default_worker(worker_buf, sizeof worker_buf);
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
        };
        if (inv_session_open(&ic, &ip, &rc) < 0) {
            perror(inv_out);
            b->close(b);
            csv_store_close(&store);
            return 1;
        }
        cfg.hooks = (pipeline_hooks){
            .on_event = inv_session_on_event, .on_tick = inv_session_on_tick, .ctx = &ic};
        fprintf(stderr,
                "crop_guard: investigate: motion + %" PRIu64 " echo(es) in [%" PRIu64 ", %" PRIu64
                "] cm -> %s --clip-s=%" PRIu64 "; cooldown %" PRIu64 " s; results %s\n",
                confirm, min_cm, alert_cm, worker, clip_s, cooldown_s, inv_out);
    }
    static const char *const range_names[] = {"off", "always", "motion"};
    fprintf(stderr, "crop_guard: mode=%s backend=%s range=%s alert_cm=%" PRIu64 " out=%s%s\n",
            pipeline_mode_name(cfg.mode), b->name, range_names[cfg.range], alert_cm, out,
            cfg.duration_ns ? "" : " (Ctrl-C to stop)");

    pipeline_stats stats;
    struct rusage ru0, ru1;
    getrusage(RUSAGE_SELF, &ru0);
    uint64_t t0 = clk.now(clk.ctx);
    int rc = pipeline_run(&cfg, b, &clk, &store, &stop_requested, &stats);
    uint64_t wall_us = (clk.now(clk.ctx) - t0) / 1000;
    getrusage(RUSAGE_SELF, &ru1);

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
    return (rc == 0 && stats.store_errors == 0 && inv_ok) ? 0 : 1;
}
