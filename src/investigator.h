/* Runs one investigation at a time as a child process and records its
 * unified result (integration slice 1). Used by crop_guard --investigate.
 *
 * The worker (crop_investigate) is started with fork/execvp via proc.c; its
 * stdout+stderr go to <log_dir>/<inv_id>.log. crop_guard keeps running its
 * sensor loop and calls inv_runner_poll() from the pipeline's tick hook, which
 * reaps the child without blocking (waitpid WNOHANG) and enforces a watchdog:
 * SIGINT at the deadline, SIGKILL after the grace period. Every investigation,
 * including failed ones, produces one row in the results CSV. */
#ifndef INVESTIGATOR_H
#define INVESTIGATOR_H

#include "investigate.h"
#include "mono_clock.h"
#include "proc.h"

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define INV_MAX_EXTRA_ARGS 8

typedef struct {
    const char       *worker;      /* path of crop_investigate */
    const char       *out_csv;     /* unified results, appended */
    const char       *log_dir;     /* per-investigation worker logs (must exist) */
    unsigned          clip_s;      /* passed as --clip-s */
    const char       *extra_args[INV_MAX_EXTRA_ARGS + 1]; /* more worker args, NULL-ended */
    uint64_t          timeout_ns;  /* SIGINT after this long */
    uint64_t          grace_ns;    /* then SIGKILL after this */
    const mono_clock *clk;         /* pipeline clock: timestamps in the results */
    /* Optional: called after every result row (stored = row written and
     * fsync'd), e.g. for the system log. */
    void (*on_done)(void *ctx, const inv_row *row, bool stored);
    void *on_done_ctx;
} inv_runner_config;

typedef struct {
    uint64_t started, finished, spawn_errors, write_errors;
} inv_runner_stats;

typedef struct {
    inv_runner_config c;
    int               csv_fd;
    mono_clock        real;        /* watchdog clock */
    bool              busy;
    pid_t             pid;
    inv_trigger       trig;
    struct timespec   wall_trigger;
    uint64_t          t_spawn;     /* pipeline clock */
    uint64_t          deadline, kill_at; /* real clock */
    bool              sent_int, sent_kill, timed_out, interrupted;
    char              id[64];
    char              log_path[512];
    unsigned          seq;
    uint64_t          next_event_id; /* continues after the file's largest event_id */
    inv_runner_stats  stats;
} inv_runner;

/* Opens (creating, with header if empty) the results CSV and continues its
 * event_id sequence. Returns 0; -1 with errno set; or INV_OPEN_OLD_FORMAT if
 * the file is not empty and its header is not INV_CSV_HEADER (the file is
 * left untouched: move it aside). */
#define INV_OPEN_OLD_FORMAT (-2)
int inv_runner_open(inv_runner *r, const inv_runner_config *c);
bool inv_runner_busy(const inv_runner *r);
/* Starts an investigation. Returns 0 if the worker is running, or -1 if it
 * could not be started; that case is already recorded as a spawn_error row,
 * and the caller should treat the investigation as done. */
int inv_runner_start(inv_runner *r, const inv_trigger *t);
/* Non-blocking. Returns true if the running investigation finished during
 * this call (its row has been written). */
bool inv_runner_poll(inv_runner *r);
/* Blocking end of run: waits for a running investigation (bounded by its
 * watchdog); if *stop is or becomes non-zero, interrupts it first. stop may
 * be NULL. */
void inv_runner_finish(inv_runner *r, volatile sig_atomic_t *stop);
void inv_runner_close(inv_runner *r);

/* ---------- glue for pipeline_hooks ---------- */

/* Policy + runner, driven by the pipeline: set pipeline_config.hooks to
 * {inv_session_on_event, inv_session_on_tick, &session}. */
typedef struct {
    inv_policy pol;
    inv_runner run;
    mono_clock real;
    uint64_t   next_poll_real;
    /* Optional: asked at each trigger; true = do not start a worker (e.g. the
     * disk is nearly full). The trigger is then closed at once (cooldown as
     * after a real investigation) and on_skip is told. */
    bool (*suspended)(void *ctx);
    void (*on_skip)(void *ctx, const inv_trigger *t);
    void *suspend_ctx;
    uint64_t skipped;
} inv_session;

/* inv_policy_init(&s->pol) + inv_runner_open(&s->run). Returns 0 or -1 (errno). */
int inv_session_open(inv_session *s, const inv_params *p, const inv_runner_config *c);
void inv_session_on_event(void *ctx, const event_record *r);
void inv_session_on_tick(void *ctx, uint64_t now_ns); /* polls the worker at most every 50 ms */

#endif
