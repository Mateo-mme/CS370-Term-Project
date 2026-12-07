/* Sensor pipeline: GPIO input (interrupt-driven or polled) -> state machines
 * (PIR motion, HC-SR04 echo timing) -> CSV storage. */
#ifndef PIPELINE_H
#define PIPELINE_H

#include "csv_store.h"
#include "gpio_backend.h"
#include "mono_clock.h"

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum { PIPE_IRQ, PIPE_POLL } pipe_mode;

/* When the HC-SR04 is triggered. RANGE_ON_MOTION is the integrated behaviour:
 * the PIR gates ranging, so the distance sensor only runs while something is
 * moving. */
/* RANGE_EXTERNAL: range while cfg->range_gate(ctx) returns true (used by the
 * HC-SR04 sensor process, whose gate is set by the supervisor). */
typedef enum { RANGE_OFF = 0, RANGE_ALWAYS, RANGE_ON_MOTION, RANGE_EXTERNAL } range_policy;

/* Optional observer, used by crop_guard --investigate (all fields NULL = no
 * hooks, and the pipeline behaves exactly as without them).
 *   on_event: called after each event has been stored (and printed).
 *   on_tick:  called once per loop pass with the pipeline clock's now; in irq
 *             mode at least every 100 ms, in poll mode every sample. */
typedef struct {
    void (*on_event)(void *ctx, const event_record *r);
    void (*on_tick)(void *ctx, uint64_t now_ns);
    void *ctx;
} pipeline_hooks;

typedef struct {
    pipe_mode    mode;
    unsigned int pir_pin;           /* PIR input line; 0 = PIN_PIR (GPIO26) */
    uint64_t     poll_interval_ns;  /* poll mode: time between samples */
    uint64_t     debounce_ns;       /* PIR stability window; 0 = none */
    uint64_t     duration_ns;       /* stop after this long; 0 = until *stop */
    range_policy range;             /* when to trigger the HC-SR04 */
    uint64_t     range_interval_ns; /* HC-SR04 trigger period, >= 60 ms (unless RANGE_OFF) */
    double       alert_cm;          /* threat if motion + echo closer than this; 0 = off */
    bool         print_events;      /* also print each stored event to stdout */
    pipeline_hooks hooks;           /* optional; zero-initialised = none */
    /* Sensor processes (Mechanism E). All default to the single-process
     * behaviour when zero. */
    bool         no_pir;            /* never read or watch the PIR line */
    bool       (*range_gate)(void *ctx); /* RANGE_EXTERNAL */
    void        *range_gate_ctx;
    uint64_t     max_wait_ns;       /* irq: longest blocking wait; 0 = 100 ms */
} pipeline_config;

typedef struct {
    uint64_t pir_edges;    /* irq: PIR edges delivered by the kernel */
    uint64_t samples;      /* poll: PIR reads */
    uint64_t overruns;     /* poll: samples taken late (missed their slot) */
    uint64_t echo_edges;   /* irq: ECHO edges delivered by the kernel */
    uint64_t echo_samples; /* poll: ECHO reads while busy-waiting for the echo */
    uint64_t ranges;       /* distance measurements completed (incl. timeouts) */
    uint64_t range_timeouts;
    uint64_t threats;      /* threat events emitted */
    uint64_t events;       /* events stored */
    uint64_t store_errors; /* events that failed to store */
} pipeline_stats;

const char *pipeline_mode_name(pipe_mode mode);

/* Runs until duration_ns elapses or *stop becomes nonzero (stop may be NULL).
 * store may be NULL (events then go only to the hooks; stats.events still
 * counts them).
 * The backend must be opened with edges for PIPE_IRQ. Returns 0, or -1 on a
 * GPIO error. Storage failures are counted in stats and do not stop the run. */
int pipeline_run(const pipeline_config *cfg, gpio_backend *b, const mono_clock *clk,
                 csv_store *store, volatile sig_atomic_t *stop, pipeline_stats *stats);

#endif
