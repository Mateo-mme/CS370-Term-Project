/* Health monitor (slice 2): cumulative counts, sensor fault / recovery
 * detection and the heartbeat, all written to the system log (runlog.h).
 *
 * Fed from the pipeline hooks (every stored sensor event, every tick) and
 * from the investigation runner (every result row). Time is the pipeline
 * clock, so mocked runs are deterministic.
 *
 * Faults (one "sensor_fault" line when one starts, one "sensor_recovered"
 * line when it ends; never repeated while active):
 *   hcsr04  - fault_echoes consecutive readings without a valid echo
 *             (timeout or out of range); recovers at the next valid echo.
 *   pir     - motion held continuously for pir_stuck_ns; recovers at motion_end.
 *   camera  - camera_fails consecutive investigations whose status is not ok
 *             (interrupted ones do not count); recovers at the next ok.
 *   storage - a sensor-CSV or results-CSV write failed ("storage_error");
 *             recovers ("storage_recovered") at the next successful write.
 *   disk    - free space on disk_dir below min_free_mb ("storage_low"),
 *             checked every disk_check_ns; recovers ("storage_ok") when it is
 *             back above. While active, crop_guard skips investigations. */
#ifndef MONITOR_H
#define MONITOR_H

#include "event.h"
#include "investigate.h"
#include "mono_clock.h"
#include "procstat.h"
#include "runlog.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t motion_episodes, distance_readings, range_timeouts, threats;
    uint64_t investigations, inv_ok, inv_failed, bird, no_bird, unknown;
    uint64_t faults;
} mon_counts;

/* Adds one sensor-CSV line (as written by csv_store) to c. The header and
 * unparsable lines are ignored. */
void mon_count_sensor_line(mon_counts *c, const char *line);
/* Adds one results-CSV data line (inv_format_row) to c. */
void mon_count_inv_line(mon_counts *c, const char *line);
/* Scans a whole file (missing file = nothing). investigations: true for the
 * results CSV, false for the sensor CSV. Returns 0 or -1 (read error). */
int mon_count_file(mon_counts *c, const char *path, bool investigations);

typedef enum { MON_HCSR04, MON_PIR, MON_CAMERA, MON_STORAGE, MON_DISK, MON_NFAULTS } mon_fault_id;

typedef struct {
    bool     active;
    uint64_t since_ns;
} mon_fault;

typedef struct {
    unsigned fault_echoes;  /* default 10 */
    uint64_t pir_stuck_ns;  /* default 600 s */
    unsigned camera_fails;  /* default 2 */
    uint64_t heartbeat_ns;  /* default 3600 s */
    const char *disk_dir;   /* NULL = no free-space check */
    uint64_t min_free_mb;   /* default 1024 */
    uint64_t disk_check_ns; /* default 10 s */
} mon_params;

/* Free space (MiB available to this user) on the file system holding dir,
 * via statvfs. Returns 0, or -1 with errno. */
int mon_disk_free_mb(const char *dir, uint64_t *mb);

void mon_params_default(mon_params *p);

typedef struct {
    mon_params        p;
    runlog           *log;
    const mono_clock *clk;
    mon_counts        total;      /* cumulative, including restored */
    mon_counts        at_last_hb; /* total at the previous heartbeat */
    uint64_t          start_ns, next_hb_ns, heartbeats;
    uint64_t          last_event_ns;
    bool              have_event;
    bool              motion;
    uint64_t          motion_ns;
    unsigned          bad_echoes, camera_fail_run;
    mon_fault         f[MON_NFAULTS];
    uint64_t          store_errors_seen, events_seen; /* sensor-CSV store watcher */
    bool              storage_results; /* the storage fault came from the results CSV */
    const resmon     *res;             /* optional: per-process RSS/CPU in heartbeats */
    int             (*disk_free)(const char *dir, uint64_t *mb); /* default mon_disk_free_mb */
    bool              disk_known;
    uint64_t          disk_free_mb, next_disk_ns;
    /* Optional: adds fields to each heartbeat (e.g. process liveness). */
    void            (*hb_extra)(void *ctx, runlog_line *ln);
    void             *hb_extra_ctx;
} monitor;

/* restored may be NULL (start from zero). now_ns: pipeline clock. */
void mon_init(monitor *m, const mon_params *p, runlog *log, const mono_clock *clk,
              const mon_counts *restored, uint64_t now_ns);
void mon_on_event(monitor *m, const event_record *r);
/* Heartbeat, the PIR stuck check and the free-space check. */
void mon_on_tick(monitor *m, uint64_t now_ns);
/* Sensor-CSV store watcher: pass the pipeline's running totals. */
void mon_on_store_stats(monitor *m, uint64_t events_stored, uint64_t store_errors,
                        uint64_t now_ns);
/* One investigation result (inv_runner_config.on_done). */
void mon_on_investigation(monitor *m, const inv_row *row, bool stored);

const char *mon_fault_name(mon_fault_id id);
/* True while free space is below the floor (investigations should not start). */
bool mon_disk_low(const monitor *m);
/* Comma-separated active faults, or "none". */
void mon_active_faults(const monitor *m, char *buf, size_t n);
/* Appends the cumulative counts as fields (used by startup/heartbeat/shutdown). */
void mon_put_counts(runlog_line *ln, const mon_counts *c, const char *prefix);

#endif
