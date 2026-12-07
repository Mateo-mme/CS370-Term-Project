#include "guard_multi.h"

#include "csv.h"

#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define MS_NS 1000000ULL

typedef struct {
    const multi_config *cfg;
    const multi_deps   *d;
    pipeline_stats     *st;
    multi_state        *ms;
    /* argv storage for the children */
    char mode[24], pin[32], range[32], poll_us[32], debounce[32], chip[300];
} rt;

static void log_line(const rt *r, const char *level, const char *event, const sup_child *c,
                     const char *k1, const char *v1, const char *k2, uint64_t v2)
{
    runlog_line ln;
    struct timespec w;
    r->d->clk->wall(r->d->clk->ctx, &w);
    runlog_begin(&ln, w, level, event);
    if (c) {
        runlog_str(&ln, "name", c->name);
        runlog_i64(&ln, "pid", (int64_t)c->last_pid);
    }
    if (k1)
        runlog_str(&ln, k1, v1);
    if (k2)
        runlog_u64(&ln, k2, v2);
    runlog_commit(r->d->log, &ln);
}

/* Stores r (sensor CSV), prints it, and passes it to the hooks: the same
 * steps as pipeline.c's store_event. */
static void store_event(rt *r, event_record *e)
{
    e->mode = pipeline_mode_name(r->cfg->mode);
    r->d->clk->wall(r->d->clk->ctx, &e->t_wall);
    if (!r->d->store || csv_store_append(r->d->store, e) == 0) {
        r->st->events++;
    } else if (r->st->store_errors++ == 0) {
        perror("csv_store_append");
    }
    if (r->cfg->print_events) {
        char row[256];
        if (csv_format_record(row, sizeof row, e) > 0)
            fputs(row, stdout);
        fflush(stdout);
    }
    if (r->d->hooks.on_event)
        r->d->hooks.on_event(r->d->hooks.ctx, e);
}

static void handle_event(rt *r, const sup_child *from, event_record e)
{
    multi_state *ms = r->ms;
    bool from_pir = from == &ms->pir;
    bool is_motion = e.kind == EV_MOTION_START || e.kind == EV_MOTION_END;
    if (from_pir != is_motion) { /* a child reporting the other sensor: ignore */
        ms->foreign_events++;
        return;
    }
    if (is_motion) {
        r->st->pir_edges++;
        ms->motion = e.kind == EV_MOTION_START;
        if (ms->motion)
            ms->alerted = false; /* new episode */
        store_event(r, &e);
        return;
    }
    r->st->ranges++;
    if (e.distance_cm < 0)
        r->st->range_timeouts++;
    store_event(r, &e);
    /* Sensor fusion (same rule as pipeline.c): motion + a close, valid echo. */
    if (r->cfg->alert_cm > 0 && ms->motion && !ms->alerted && e.echo_ok &&
        e.distance_cm <= r->cfg->alert_cm) {
        ms->alerted = true;
        r->st->threats++;
        e.kind = EV_THREAT;
        store_event(r, &e);
    }
}

static void on_line(void *ctx, sup_child *c, const char *line, uint64_t now)
{
    (void)now;
    rt *r = ctx;
    ipc_msg m;
    switch (ipc_parse(line, &m)) {
    case IPC_EVENT:
        handle_event(r, c, m.ev);
        break;
    case IPC_HELLO:
    case IPC_HEARTBEAT:
    case IPC_ERR: /* reason kept by the supervisor and logged with the exit */
        break;
    default:
        r->ms->bad_lines++;
        break;
    }
}

/* One line per process; a child that is not running has pid 0. */
static void write_pid_file(const rt *r)
{
    const char *path = r->cfg->pid_file;
    if (!path)
        return;
    char tmp[512];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp)
        return;
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    fprintf(f, "crop_guard %ld\n", (long)getpid());
    fprintf(f, "pir %ld\n", r->ms->pir.running ? (long)r->ms->pir.pid : 0L);
    if (r->cfg->range != RANGE_OFF)
        fprintf(f, "hcsr04 %ld\n", r->ms->hc.running ? (long)r->ms->hc.pid : 0L);
    if (fclose(f) == 0)
        rename(tmp, path);
    else
        unlink(tmp);
}

static void put_child(runlog_line *ln, const sup_child *c)
{
    char key[40];
    snprintf(key, sizeof key, "proc_%s", c->name);
    runlog_str(ln, key, c->up ? "up" : c->running ? "starting" : "down");
    snprintf(key, sizeof key, "pid_%s", c->name);
    runlog_i64(ln, key, c->running ? (int64_t)c->pid : 0);
    snprintf(key, sizeof key, "restarts_%s", c->name);
    runlog_u64(ln, key, c->downs);
}

void multi_put_liveness(const multi_state *ms, bool with_hc, runlog_line *ln)
{
    runlog_str(ln, "proc_crop_guard", "up");
    runlog_i64(ln, "pid_crop_guard", (int64_t)getpid());
    put_child(ln, &ms->pir);
    if (with_hc)
        put_child(ln, &ms->hc);
    runlog_str(ln, "mode", ms->mode_known ? inv_mode_name(ms->mode) : "starting");
}

static void on_change(void *ctx, sup_child *c, sup_change what, uint64_t now)
{
    rt *r = ctx;
    (void)now;
    switch (what) {
    case SUP_STARTED:
        log_line(r, "info", "process_start", c, NULL, NULL, "attempt", c->starts);
        if (r->d->res)
            resmon_track(r->d->res, c->name, c->pid);
        write_pid_file(r);
        break;
    case SUP_UP:
        log_line(r, "info", "process_up", c, NULL, NULL, "restarts", c->downs);
        if (c == &r->ms->hc)
            r->ms->range_known = false; /* tell the new process the current gate */
        break;
    case SUP_START_FAILED:
        log_line(r, "error", "process_start_failed", c, "reason", c->reason, NULL, 0);
        break;
    case SUP_DOWN: {
        runlog_line ln;
        struct timespec w;
        r->d->clk->wall(r->d->clk->ctx, &w);
        runlog_begin(&ln, w, "warn", "process_exit");
        runlog_str(&ln, "name", c->name);
        runlog_i64(&ln, "pid", (int64_t)c->last_pid);
        runlog_str(&ln, "reason", c->reason);
        runlog_u64(&ln, "failures_in_row", c->failures);
        runlog_dbl(&ln, "restart_in_s", (double)c->delay_ns / 1e9, 1);
        runlog_commit(r->d->log, &ln);
        if (r->d->res)
            resmon_untrack(r->d->res, c->name);
        write_pid_file(r);
        if (c == &r->ms->pir) {
            r->ms->motion = false; /* unknown while the PIR process is down */
            r->ms->alerted = false;
        }
        break;
    }
    }
}

static inv_mode decide_mode(const rt *r, bool *pir_ok, bool *dist_ok, bool *hc_fault)
{
    const multi_state *ms = r->ms;
    *pir_ok = ms->pir.up;
    *hc_fault = r->d->mon && r->d->mon->f[MON_HCSR04].active;
    *dist_ok = r->cfg->range != RANGE_OFF && ms->hc.up && !*hc_fault;
    if (r->cfg->range == RANGE_OFF)
        return *pir_ok ? INV_BOTH : INV_NONE; /* distance is not part of this setup */
    if (*pir_ok && *dist_ok)
        return INV_BOTH;
    if (*pir_ok)
        return INV_MOTION_ONLY;
    if (*dist_ok)
        return INV_DISTANCE_ONLY;
    return INV_NONE;
}

static void update_mode(rt *r, uint64_t now)
{
    multi_state *ms = r->ms;
    bool pir_ok, dist_ok, hc_fault;
    inv_mode m = decide_mode(r, &pir_ok, &dist_ok, &hc_fault);
    /* At startup, wait for both children (or the grace period) before any verdict. */
    if (!ms->mode_known && m != INV_BOTH && now < ms->start_ns + r->cfg->startup_grace_ns)
        return;
    if (ms->mode_known && m == ms->mode)
        return;
    bool was_known = ms->mode_known;
    ms->mode_known = true;
    ms->mode = m;
    if (r->d->inv)
        inv_set_mode(&r->d->inv->pol, m);
    if (m == INV_BOTH && !was_known)
        return; /* normal start: nothing to report */
    runlog_line ln;
    struct timespec w;
    r->d->clk->wall(r->d->clk->ctx, &w);
    runlog_begin(&ln, w, m == INV_BOTH ? "info" : "warn", m == INV_BOTH ? "restored" : "degraded");
    runlog_str(&ln, "mode", inv_mode_name(m));
    runlog_str(&ln, "pir", pir_ok ? "up" : "down");
    if (r->cfg->range != RANGE_OFF)
        runlog_str(&ln, "hcsr04", hc_fault ? "fault" : ms->hc.up ? "up" : "down");
    runlog_commit(r->d->log, &ln);
}

static void update_gate(rt *r)
{
    multi_state *ms = r->ms;
    if (r->cfg->range == RANGE_OFF || !ms->hc.up)
        return;
    bool want = r->cfg->range == RANGE_ALWAYS || ms->motion ||
                (ms->mode_known && ms->mode == INV_DISTANCE_ONLY);
    if (ms->range_known && want == ms->range_on)
        return;
    char line[32];
    if (ipc_format_range(line, sizeof line, want) > 0 && sup_send(&ms->hc, line) == 0) {
        ms->range_known = true;
        ms->range_on = want;
    }
}

int multi_run(const multi_config *cfg_in, const multi_deps *d, volatile sig_atomic_t *stop,
              pipeline_stats *st, multi_state *ms)
{
    multi_config cfg = *cfg_in;
    if (!cfg.startup_grace_ns)
        cfg.startup_grace_ns = 5000 * MS_NS;
    *st = (pipeline_stats){0};
    memset(ms, 0, sizeof *ms);
    rt r = {.cfg = &cfg, .d = d, .st = st, .ms = ms};
    sup_callbacks cb = {.on_line = on_line, .on_change = on_change, .ctx = &r};

    snprintf(r.mode, sizeof r.mode, "--mode=%s", pipeline_mode_name(cfg.mode));
    snprintf(r.pin, sizeof r.pin, "--pir-pin=%u", cfg.pir_pin ? cfg.pir_pin : PIN_PIR);
    snprintf(r.range, sizeof r.range, "--range-ms=%" PRIu64, cfg.range_ms);
    snprintf(r.poll_us, sizeof r.poll_us, "--poll-us=%" PRIu64, cfg.poll_us);
    snprintf(r.debounce, sizeof r.debounce, "--debounce-ms=%" PRIu64, cfg.debounce_ms);
    snprintf(r.chip, sizeof r.chip, "--chip=%s", cfg.chip ? cfg.chip : "/dev/gpiochip0");
    char *pir_argv[] = {(char *)cfg.sensor_bin, "--sensor=pir", r.mode, r.pin, r.poll_us,
                        r.debounce, r.chip, NULL};
    char *hc_argv[] = {(char *)cfg.sensor_bin, "--sensor=hcsr04", r.mode, r.range, r.poll_us,
                       r.chip, NULL};

    uint64_t now = d->clk->now(d->clk->ctx);
    ms->start_ns = now;
    sup_child_init(&ms->pir, "pir", pir_argv, &cfg.sup, now);
    sup_child_init(&ms->hc, "hcsr04", hc_argv, &cfg.sup, now);
    bool use_hc = cfg.range != RANGE_OFF;

    for (;;) {
        now = d->clk->now(d->clk->ctx);
        if ((stop && *stop) || (cfg.duration_ns && now - ms->start_ns >= cfg.duration_ns))
            break;

        sup_service(&ms->pir, now, &cb);
        if (use_hc)
            sup_service(&ms->hc, now, &cb);
        update_mode(&r, now);
        update_gate(&r);
        if (d->hooks.on_tick)
            d->hooks.on_tick(d->hooks.ctx, now);

        struct pollfd fds[2];
        nfds_t n = 0;
        if (sup_fd(&ms->pir) >= 0)
            fds[n++] = (struct pollfd){.fd = sup_fd(&ms->pir), .events = POLLIN};
        if (use_hc && sup_fd(&ms->hc) >= 0)
            fds[n++] = (struct pollfd){.fd = sup_fd(&ms->hc), .events = POLLIN};
        int timeout_ms = 100;
        if (cfg.duration_ns) {
            uint64_t end = ms->start_ns + cfg.duration_ns;
            now = d->clk->now(d->clk->ctx);
            uint64_t left_ms = end > now ? (end - now + MS_NS - 1) / MS_NS : 0;
            if (left_ms < (uint64_t)timeout_ms)
                timeout_ms = (int)left_ms;
        }
        if (poll(fds, n, timeout_ms) < 0 && errno != EINTR) {
            perror("poll");
            struct timespec nap = {0, 50 * 1000000L};
            nanosleep(&nap, NULL); /* do not spin */
        }
    }
    sup_stop(&ms->pir, 1000 * MS_NS);
    if (use_hc)
        sup_stop(&ms->hc, 1000 * MS_NS);
    if (cfg.pid_file)
        unlink(cfg.pid_file);
    return 0;
}
