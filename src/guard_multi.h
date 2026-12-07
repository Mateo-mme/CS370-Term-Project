/* crop_guard's multi-process runtime (slice 3, Mechanism E).
 *
 * The PIR and the HC-SR04 each run in their own supervised process
 * (crop_sensor). This loop:
 *   - services both children (start, read IPC lines, detect exit/hang,
 *     restart with backoff; supervisor.h) and logs every change;
 *   - turns their lines into event_records, stores them in the sensor CSV
 *     (the single writer: same format as --arch=single), applies the threat
 *     fusion (same rule as pipeline.c), and passes every stored record and a
 *     tick (at least every 100 ms) to the same hooks the pipeline would call;
 *   - gates ranging: sends "range on/off" to the HC-SR04 process on PIR
 *     motion (or keeps it on when the PIR process is down);
 *   - decides the investigation mode from what is available: both sensors,
 *     distance only (PIR process down), motion only (HC-SR04 process down or
 *     an hcsr04 sensor fault), or none; every change is logged.
 * It never blocks for long: one poll() on the children's pipes, <= 100 ms. */
#ifndef GUARD_MULTI_H
#define GUARD_MULTI_H

#include "csv_store.h"
#include "investigator.h"
#include "monitor.h"
#include "pipeline.h"
#include "procstat.h"
#include "runlog.h"
#include "supervisor.h"

#include <signal.h>

typedef struct {
    const char  *sensor_bin;   /* path of crop_sensor */
    const char  *chip;
    pipe_mode    mode;
    unsigned int pir_pin;
    uint64_t     poll_us, debounce_ms, range_ms;
    range_policy range;        /* OFF (no HC-SR04 process), ALWAYS or ON_MOTION */
    double       alert_cm;
    uint64_t     duration_ns;  /* 0 = until *stop */
    bool         print_events;
    sup_params   sup;
    uint64_t     startup_grace_ns; /* no "degraded" verdict before this (default 5 s) */
    const char  *pid_file;     /* NULL = none; "crop_guard <pid>", "pir <pid>", "hcsr04 <pid>"
                                  lines, rewritten (tmp + rename) whenever a child starts */
} multi_config;

typedef struct {
    csv_store        *store;
    const mono_clock *clk;
    pipeline_hooks    hooks; /* called exactly as pipeline_run would */
    runlog           *log;
    resmon           *res;   /* may be NULL */
    const monitor    *mon;   /* for the hcsr04 fault state; may be NULL */
    inv_session      *inv;   /* may be NULL */
} multi_deps;

typedef struct {
    sup_child pir, hc;
    bool      motion, alerted;
    bool      range_known, range_on;
    bool      mode_known;
    inv_mode  mode;
    uint64_t  start_ns;
    uint64_t  bad_lines, foreign_events;
} multi_state;

/* Process liveness for the heartbeat (slice 4):
 *   proc_crop_guard=up pid_crop_guard=N
 *   proc_pir=up|starting|down pid_pir=N|0 restarts_pir=N  (same for hcsr04 if with_hc)
 *   (starting = process exists but has not said hello yet; restarts = downs) 
 *   mode=both|distance_only|motion_only|none|starting */
void multi_put_liveness(const multi_state *ms, bool with_hc, runlog_line *ln);

/* Runs until the duration ends or *stop is set, then stops both children.
 * Fills *st like pipeline_run (events, store_errors, ranges, range_timeouts,
 * threats; pir_edges counts motion events). Returns 0. */
int multi_run(const multi_config *cfg, const multi_deps *d, volatile sig_atomic_t *stop,
              pipeline_stats *st, multi_state *ms);

#endif
