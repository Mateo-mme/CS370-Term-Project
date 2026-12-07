/* When to investigate, and the investigation's unified result row
 * (integration slice 1). Pure logic: no processes, no files, no GPIO.
 *
 * Decision (both sensors must agree):
 *   - the PIR's committed state is motion, and
 *   - `confirm` consecutive valid HC-SR04 echoes lie in [min_cm, alert_cm]
 *     (a timeout, an invalid echo or an out-of-band reading resets the count),
 *   - no investigation is running and the cooldown since the last one has
 *     passed, and none has started yet in this motion episode. */
#ifndef INVESTIGATE_H
#define INVESTIGATE_H

#include "event.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

typedef struct {
    double   min_cm;      /* default 20: closer = something on/at the sensor */
    double   alert_cm;    /* default 200 (crop_guard --alert-cm) */
    unsigned confirm;     /* consecutive readings, default 2 (>= 1) */
    uint64_t cooldown_ns; /* after an investigation ends, default 30 s */
} inv_params;

void inv_params_default(inv_params *p);

/* Which sensors the decision may use (slice 3, degraded operation). */
typedef enum {
    INV_BOTH = 0,      /* normal: PIR motion AND confirmed distance */
    INV_DISTANCE_ONLY, /* PIR unavailable: confirmed in-band distance alone */
    INV_MOTION_ONLY,   /* HC-SR04 unavailable: PIR motion_start alone */
    INV_NONE,          /* neither sensor: never investigate */
} inv_mode;

const char *inv_mode_name(inv_mode m);

typedef struct {
    uint64_t t_motion_ns;  /* motion_start edge of this episode (distance-only:
                              the first in-band reading) */
    uint64_t t_trigger_ns; /* edge time of the confirming echo (motion-only:
                              the motion_start edge) */
    double   distance_cm;  /* the confirming reading; negative = none (motion-only) */
    unsigned readings;     /* consecutive in-band readings counted (0 = none) */
    inv_mode mode;         /* the rule that decided */
} inv_trigger;

typedef struct {
    inv_params p;
    bool       motion;
    bool       episode_done; /* an investigation already started this episode */
    bool       busy;
    bool       have_done;
    unsigned   count;
    uint64_t   motion_ns;
    uint64_t   last_done_ns;
    inv_mode   mode;
} inv_policy;

void inv_policy_init(inv_policy *s, const inv_params *p);
/* Feed every stored sensor event. Returns true (and fills *out, and marks the
 * policy busy) when an investigation should start now. */
bool inv_on_event(inv_policy *s, const event_record *r, inv_trigger *out);
/* The investigation ended (successfully or not) at now_ns (pipeline clock). */
void inv_on_done(inv_policy *s, uint64_t now_ns);
/* Switches the rule (normal or degraded). Resets the reading count and the
 * episode, so a new rule starts from fresh evidence; busy and the cooldown
 * are kept. */
void inv_set_mode(inv_policy *s, inv_mode m);

/* ---------- worker result ---------- */

/* The worker prints one "result.<key>=<value>" line per key to stdout. */
typedef struct {
    char   status[24];  /* ok, camera_error, frames_error, features_error, ... */
    char   verdict[16]; /* bird, no_bird, unknown */
    char   rule[48];
    long   n_frames, n_fg;
    double mean_fg, max_fg;
    char   video[512];
    char   frames_dir[512];
} inv_worker_result;

/* Scans text (the worker's log) for result.<key>= lines; later lines win.
 * Unknown keys are ignored. Returns the number of known keys found (0 if the
 * worker printed nothing usable). */
int inv_parse_result(const char *text, inv_worker_result *out);

/* ---------- unified result row ---------- */

/* event_id: 1, 2, 3, ... across restarts (crop_guard continues after the
 * largest id already in the file). Column indexes are used by monitor.c. */
#define INV_CSV_HEADER                                                                    \
    "event_id,inv_id,t_motion_mono_ns,t_trigger_mono_ns,t_trigger_wall,trigger_distance_cm,"      \
    "close_readings,spawn_latency_ms,total_ms,status,worker_exit,verdict,rule,n_frames," \
    "n_fg_frames,mean_fg_frac,max_fg_frac,video,frames_dir,log\n"

#define INV_COL_EVENT_ID 0
#define INV_COL_STATUS   9
#define INV_COL_VERDICT  11

typedef struct {
    uint64_t           event_id;
    const char        *inv_id;
    inv_trigger        trig;
    struct timespec    t_trigger_wall;
    double             spawn_latency_ms; /* negative = not spawned */
    double             total_ms;         /* trigger -> result */
    const char        *status;           /* final status, decided by the parent */
    int                worker_exit;      /* -1 if none (spawn error, signal) */
    inv_worker_result  w;                /* empty fields if the worker printed none */
    const char        *log;
} inv_row;

/* One CSV row with trailing newline. Returns its length, or -1 if it does not fit. */
int inv_format_row(char *dst, size_t n, const inv_row *r);

/* Splits the first max_fields fields of a results-CSV line written by
 * inv_format_row. Only fields before `video` are supported: none of them can
 * contain a comma or quote (ids, numbers, status/verdict/rule words), so a
 * plain split is exact there. fields[k] point into line (modified in place).
 * Returns the number of fields found (<= max_fields). */
int inv_split_prefix(char *line, char **fields, int max_fields);

#endif
