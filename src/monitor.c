#include "monitor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>

#define S_NS 1000000000ULL

void mon_params_default(mon_params *p)
{
    *p = (mon_params){
        .fault_echoes = 10,
        .pir_stuck_ns = 600 * S_NS,
        .camera_fails = 2,
        .heartbeat_ns = 3600 * S_NS,
        .min_free_mb = 1024,
        .disk_check_ns = 10 * S_NS,
    };
}

int mon_disk_free_mb(const char *dir, uint64_t *mb)
{
    struct statvfs v;
    if (statvfs(dir, &v) != 0)
        return -1;
    *mb = (uint64_t)v.f_bavail * (uint64_t)v.f_frsize / (1024 * 1024);
    return 0;
}

/* ---------- counting stored files ---------- */

void mon_count_sensor_line(mon_counts *c, const char *line)
{
    /* t_mono_ns,t_wall_iso,mode,event,distance_cm,... : no field can contain a
     * comma or quote, so a plain split is exact. */
    const char *f[5];
    const char *p = line;
    for (int i = 0; i < 5; i++) {
        f[i] = p;
        p = strchr(p, ',');
        if (!p) {
            if (i < 4)
                return; /* header-less garbage or torn line */
            break;
        }
        p++;
    }
    size_t ev = strcspn(f[3], ",");
#define IS(name) (ev == sizeof(name) - 1 && strncmp(f[3], name, ev) == 0)
    if (IS("motion_start")) {
        c->motion_episodes++;
    } else if (IS("distance")) {
        c->distance_readings++;
        if (f[4][0] == ',' || f[4][0] == '\0' || f[4][0] == '\n')
            c->range_timeouts++; /* empty distance = no echo */
    } else if (IS("threat")) {
        c->threats++;
    }
#undef IS
}

static void count_verdict(mon_counts *c, const char *status, const char *verdict)
{
    c->investigations++;
    if (strcmp(status, "ok") == 0)
        c->inv_ok++;
    else
        c->inv_failed++;
    if (strcmp(verdict, "bird") == 0)
        c->bird++;
    else if (strcmp(verdict, "no_bird") == 0)
        c->no_bird++;
    else if (strcmp(verdict, "unknown") == 0)
        c->unknown++;
}

void mon_count_inv_line(mon_counts *c, const char *line)
{
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", line);
    char *f[INV_COL_VERDICT + 1];
    if (inv_split_prefix(buf, f, INV_COL_VERDICT + 1) != INV_COL_VERDICT + 1)
        return;
    if (strcmp(f[0], "event_id") == 0 || f[0][0] < '0' || f[0][0] > '9')
        return; /* header or torn line */
    count_verdict(c, f[INV_COL_STATUS], f[INV_COL_VERDICT]);
}

int mon_count_file(mon_counts *c, const char *path, bool investigations)
{
    FILE *fp = fopen(path, "r");
    if (!fp)
        return 0;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, fp) >= 0) {
        if (investigations)
            mon_count_inv_line(c, line);
        else
            mon_count_sensor_line(c, line);
    }
    int rc = ferror(fp) ? -1 : 0;
    free(line);
    fclose(fp);
    return rc;
}

/* ---------- logging helpers ---------- */

static const char *const fault_names[MON_NFAULTS] = {"hcsr04", "pir", "camera", "storage",
                                                      "disk"};
/* Log event names: start / end, and the key naming the component. */
static const char *start_event(mon_fault_id id)
{
    return id == MON_STORAGE ? "storage_error" : id == MON_DISK ? "storage_low" : "sensor_fault";
}
static const char *end_event(mon_fault_id id)
{
    return id == MON_STORAGE ? "storage_recovered" : id == MON_DISK ? "storage_ok"
                                                                   : "sensor_recovered";
}
static const char *target_key(mon_fault_id id)
{
    return id == MON_STORAGE || id == MON_DISK ? "target" : "sensor";
}

const char *mon_fault_name(mon_fault_id id)
{
    return id < MON_NFAULTS ? fault_names[id] : "?";
}

void mon_active_faults(const monitor *m, char *buf, size_t n)
{
    size_t len = 0;
    buf[0] = '\0';
    for (int i = 0; i < MON_NFAULTS; i++) {
        if (!m->f[i].active)
            continue;
        int k = snprintf(buf + len, n - len, "%s%s", len ? "," : "", fault_names[i]);
        if (k < 0 || (size_t)k >= n - len)
            break;
        len += (size_t)k;
    }
    if (!len)
        snprintf(buf, n, "none");
}

void mon_put_counts(runlog_line *ln, const mon_counts *c, const char *prefix)
{
    struct {
        const char *k;
        uint64_t    v;
    } f[] = {
        {"motion_episodes", c->motion_episodes}, {"distance_readings", c->distance_readings},
        {"range_timeouts", c->range_timeouts},   {"threats", c->threats},
        {"investigations", c->investigations},   {"inv_ok", c->inv_ok},
        {"inv_failed", c->inv_failed},           {"bird", c->bird},
        {"no_bird", c->no_bird},                 {"unknown", c->unknown},
        {"faults", c->faults},
    };
    char key[64];
    for (size_t i = 0; i < sizeof f / sizeof f[0]; i++) {
        snprintf(key, sizeof key, "%s%s", prefix ? prefix : "", f[i].k);
        runlog_u64(ln, key, f[i].v);
    }
}

static void begin(const monitor *m, runlog_line *ln, const char *level, const char *event)
{
    struct timespec w;
    m->clk->wall(m->clk->ctx, &w);
    runlog_begin(ln, w, level, event);
}

static void fault_start(monitor *m, mon_fault_id id, uint64_t now, const char *reason,
                        const char *k2, uint64_t v2)
{
    if (m->f[id].active)
        return;
    m->f[id] = (mon_fault){.active = true, .since_ns = now};
    m->total.faults++;
    runlog_line ln;
    begin(m, &ln, "warn", start_event(id));
    runlog_str(&ln, target_key(id), fault_names[id]);
    runlog_str(&ln, "reason", reason);
    if (k2)
        runlog_u64(&ln, k2, v2);
    if (id == MON_DISK)
        runlog_u64(&ln, "min_mb", m->p.min_free_mb);
    runlog_commit(m->log, &ln);
}

static void fault_end(monitor *m, mon_fault_id id, uint64_t now)
{
    if (!m->f[id].active)
        return;
    uint64_t down = now >= m->f[id].since_ns ? now - m->f[id].since_ns : 0;
    m->f[id].active = false;
    runlog_line ln;
    begin(m, &ln, "info", end_event(id));
    runlog_str(&ln, target_key(id), fault_names[id]);
    runlog_dbl(&ln, "down_s", (double)down / 1e9, 1);
    if (id == MON_DISK)
        runlog_u64(&ln, "free_mb", m->disk_free_mb);
    runlog_commit(m->log, &ln);
}

/* ---------- the monitor ---------- */

void mon_init(monitor *m, const mon_params *p, runlog *log, const mono_clock *clk,
              const mon_counts *restored, uint64_t now_ns)
{
    *m = (monitor){.p = *p, .log = log, .clk = clk, .start_ns = now_ns};
    if (m->p.fault_echoes == 0)
        m->p.fault_echoes = 1;
    if (m->p.camera_fails == 0)
        m->p.camera_fails = 1;
    if (m->p.heartbeat_ns == 0)
        m->p.heartbeat_ns = S_NS;
    if (m->p.disk_check_ns == 0)
        m->p.disk_check_ns = 10 * S_NS;
    if (restored)
        m->total = *restored;
    m->at_last_hb = m->total;
    m->next_hb_ns = now_ns + m->p.heartbeat_ns;
    m->disk_free = mon_disk_free_mb;
    m->next_disk_ns = now_ns; /* first tick: check (and log a fault) */
    if (m->p.disk_dir)
        m->disk_known = mon_disk_free_mb(m->p.disk_dir, &m->disk_free_mb) == 0;
}

bool mon_disk_low(const monitor *m)
{
    return m->f[MON_DISK].active;
}

static void check_disk(monitor *m, uint64_t now)
{
    if (!m->p.disk_dir || now < m->next_disk_ns)
        return;
    m->next_disk_ns = now + m->p.disk_check_ns;
    uint64_t mb;
    if (m->disk_free(m->p.disk_dir, &mb) != 0) {
        m->disk_known = false; /* cannot tell: leave the fault state as it is */
        return;
    }
    m->disk_known = true;
    m->disk_free_mb = mb;
    if (mb < m->p.min_free_mb)
        fault_start(m, MON_DISK, now, "low_free_space", "free_mb", mb);
    else
        fault_end(m, MON_DISK, now);
}

void mon_on_event(monitor *m, const event_record *r)
{
    m->last_event_ns = r->t_mono_ns;
    m->have_event = true;
    switch (r->kind) {
    case EV_MOTION_START:
        m->total.motion_episodes++;
        m->motion = true;
        m->motion_ns = r->t_mono_ns;
        break;
    case EV_MOTION_END:
        m->motion = false;
        fault_end(m, MON_PIR, r->t_mono_ns);
        break;
    case EV_DISTANCE:
        m->total.distance_readings++;
        if (r->distance_cm < 0)
            m->total.range_timeouts++;
        if (r->echo_ok) {
            m->bad_echoes = 0;
            fault_end(m, MON_HCSR04, r->t_mono_ns);
        } else if (++m->bad_echoes >= m->p.fault_echoes) {
            fault_start(m, MON_HCSR04, r->t_mono_ns,
                        r->distance_cm < 0 ? "no_echo" : "out_of_range", "readings",
                        m->bad_echoes);
        }
        break;
    case EV_THREAT:
        m->total.threats++;
        break;
    }
}

void mon_on_tick(monitor *m, uint64_t now)
{
    check_disk(m, now);
    if (m->motion && now >= m->motion_ns + m->p.pir_stuck_ns)
        fault_start(m, MON_PIR, now, "stuck_high", "held_s", (now - m->motion_ns) / S_NS);

    if (now < m->next_hb_ns)
        return;
    /* Fixed schedule (no drift from late ticks), but after a long stall the
     * next one is a full interval away: no catch-up bursts. */
    m->next_hb_ns += m->p.heartbeat_ns;
    if (m->next_hb_ns <= now)
        m->next_hb_ns = now + m->p.heartbeat_ns;
    m->heartbeats++;
    runlog_line ln;
    begin(m, &ln, "info", "heartbeat");
    runlog_u64(&ln, "seq", m->heartbeats);
    runlog_u64(&ln, "uptime_s", (now - m->start_ns) / S_NS);
    char faults[64];
    mon_active_faults(m, faults, sizeof faults);
    runlog_str(&ln, "faults", faults);
    if (m->hb_extra)
        m->hb_extra(m->hb_extra_ctx, &ln);
    if (m->p.disk_dir) {
        if (m->disk_known)
            runlog_u64(&ln, "disk_free_mb", m->disk_free_mb);
        else
            runlog_str(&ln, "disk_free_mb", "unknown");
    }
    if (m->have_event)
        runlog_dbl(&ln, "last_event_age_s",
                   now >= m->last_event_ns ? (double)(now - m->last_event_ns) / 1e9 : 0, 1);
    else
        runlog_str(&ln, "last_event_age_s", "none");
    mon_counts d = {
        .motion_episodes = m->total.motion_episodes - m->at_last_hb.motion_episodes,
        .distance_readings = m->total.distance_readings - m->at_last_hb.distance_readings,
        .range_timeouts = m->total.range_timeouts - m->at_last_hb.range_timeouts,
        .threats = m->total.threats - m->at_last_hb.threats,
        .investigations = m->total.investigations - m->at_last_hb.investigations,
        .inv_ok = m->total.inv_ok - m->at_last_hb.inv_ok,
        .inv_failed = m->total.inv_failed - m->at_last_hb.inv_failed,
        .bird = m->total.bird - m->at_last_hb.bird,
        .no_bird = m->total.no_bird - m->at_last_hb.no_bird,
        .unknown = m->total.unknown - m->at_last_hb.unknown,
        .faults = m->total.faults - m->at_last_hb.faults,
    };
    mon_put_counts(&ln, &d, "new_");
    mon_put_counts(&ln, &m->total, "total_");
    if (m->res) {
        char key[48];
        for (size_t i = 0; i < m->res->n; i++) {
            const ps_proc *p = &m->res->p[i];
            if (p->sampled) {
                snprintf(key, sizeof key, "rss_kb_%s", p->name);
                runlog_u64(&ln, key, p->rss_kb);
                snprintf(key, sizeof key, "cpu_pct_%s", p->name);
                runlog_dbl(&ln, key, p->cpu_pct, 2);
                snprintf(key, sizeof key, "rss_age_s_%s", p->name);
                runlog_dbl(&ln, key, now >= p->last_ns ? (double)(now - p->last_ns) / 1e9 : 0, 0);
            }
            snprintf(key, sizeof key, "peak_rss_kb_%s", p->name);
            runlog_u64(&ln, key, p->peak_rss_kb);
            snprintf(key, sizeof key, "peak_cpu_pct_%s", p->name);
            runlog_dbl(&ln, key, p->peak_cpu_pct, 2);
        }
    }
    runlog_commit(m->log, &ln);
    m->at_last_hb = m->total;
}

void mon_on_store_stats(monitor *m, uint64_t events_stored, uint64_t store_errors, uint64_t now)
{
    if (store_errors > m->store_errors_seen) {
        if (!m->f[MON_STORAGE].active)
            m->storage_results = false;
        fault_start(m, MON_STORAGE, now, "sensor_csv_write", "failed_rows",
                    store_errors - m->store_errors_seen);
    } else if (events_stored > m->events_seen && !m->storage_results) {
        fault_end(m, MON_STORAGE, now); /* the sensor CSV is writable again */
    }
    m->store_errors_seen = store_errors;
    m->events_seen = events_stored;
}

void mon_on_investigation(monitor *m, const inv_row *row, bool stored)
{
    uint64_t now = m->clk->now(m->clk->ctx);
    const char *status = row->status ? row->status : "";
    count_verdict(&m->total, status, row->w.verdict);

    bool ok = strcmp(status, "ok") == 0;
    runlog_line ln;
    begin(m, &ln, ok ? "info" : "warn", "investigation");
    runlog_u64(&ln, "event_id", row->event_id);
    runlog_str(&ln, "inv_id", row->inv_id);
    runlog_str(&ln, "trigger", inv_mode_name(row->trig.mode));
    runlog_u64(&ln, "pir", row->trig.mode == INV_DISTANCE_ONLY ? 0 : 1);
    if (row->trig.distance_cm >= 0)
        runlog_dbl(&ln, "distance_cm", row->trig.distance_cm, 2);
    else
        runlog_str(&ln, "distance_cm", "none");
    runlog_str(&ln, "classification", row->w.verdict[0] ? row->w.verdict : "none");
    runlog_str(&ln, "video", row->w.video[0] ? row->w.video : "none");
    runlog_str(&ln, "status", status);
    runlog_dbl(&ln, "total_ms", row->total_ms, 0);
    runlog_str(&ln, "stored", stored ? "yes" : "no");
    runlog_commit(m->log, &ln);

    if (!stored) {
        if (!m->f[MON_STORAGE].active)
            m->storage_results = true;
        fault_start(m, MON_STORAGE, now, "results_csv_write", NULL, 0);
    } else if (m->storage_results) {
        fault_end(m, MON_STORAGE, now); /* the results CSV is writable again */
    }

    if (ok) {
        m->camera_fail_run = 0;
        fault_end(m, MON_CAMERA, now);
    } else if (strcmp(status, "interrupted") != 0 &&
               ++m->camera_fail_run >= m->p.camera_fails) {
        fault_start(m, MON_CAMERA, now, status, "failed_runs", m->camera_fail_run);
    }
}
