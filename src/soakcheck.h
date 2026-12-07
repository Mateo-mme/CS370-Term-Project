/* Soak-run checker (slice 4): reads the files of one crop_guard run and
 * decides whether the system ran unattended correctly.
 *
 * Pure: every input is the whole text of a file (NULL = missing), so the
 * rules are unit-tested on fixtures. crop_soakcheck (tools/soak_check.c)
 * reads the files and prints the report.
 *
 * Checks (one line each, PASS / WARN / FAIL / INFO):
 *   duration     first startup -> shutdown >= min_duration_s; >1 startup = WARN
 *   shutdown     last log line is "event=shutdown reason=signal|duration"
 *   events       sensor CSV has rows; run_store_errors=0; CSV counts match the
 *                log's totals
 *   heartbeats   count >= duration/interval - 1; max gap <= interval + 10 s
 *   resources    rows for crop_guard (+ pir, hcsr04 under arch=multi); sample
 *                gaps; RSS growth (> 20 % and > 1 MiB = WARN); CPU mean/max
 *   faults       >= 1 sensor fault or process exit exercised, and each one
 *                recovered (sensor_recovered / process_up, restored)
 *   storage      disk_free_mb trend projected over horizon_h stays above the
 *                floor; any storage_low = FAIL
 *   investigations  counts (WARN if none) */
#ifndef SOAKCHECK_H
#define SOAKCHECK_H

#include <stddef.h>
#include <stdint.h>

typedef enum { SC_PASS, SC_INFO, SC_WARN, SC_FAIL } sc_level;

typedef struct {
    const char *name;
    sc_level    level;
    char        detail[640];
} sc_check;

#define SC_MAX_CHECKS 12

typedef struct {
    sc_check c[SC_MAX_CHECKS];
    size_t   n;
    unsigned fails, warns;
} sc_report;

typedef struct {
    uint64_t min_duration_s; /* default 1200 (the 20-minute validation) */
    uint64_t heartbeat_s;    /* 0 = from the startup line */
    uint64_t resource_s;     /* 0 = from the startup line */
    double   horizon_h;      /* storage projection, default 48 */
} sc_params;

void sc_params_default(sc_params *p);
const char *sc_level_name(sc_level l);

/* Value of " key=" in a log line (unquoted, or quoted with \" \\ escapes)
 * into buf. Returns 0, or -1 if absent. */
int sc_field(const char *line, const char *key, char *buf, size_t n);
/* "2026-12-07T16:22:19.373102Z" -> seconds since the epoch. Returns 0/-1. */
int sc_parse_iso(const char *s, double *t);

void sc_run(const sc_params *p, const char *log, const char *events_csv,
            const char *resources_csv, const char *inv_csv, sc_report *r);

#endif
