/* Supervision of the sensor processes (slice 3, Mechanism E).
 *
 * Each child is started with proc_spawn_piped (fork/execvp, no shell): its
 * stdout is a pipe of IPC lines (ipc.h) to crop_guard, its stdin a pipe for
 * commands. sup_service() is called from crop_guard's loop; it never blocks:
 *
 *   - start (or restart) the child when its restart time has come;
 *   - read whatever the child wrote (non-blocking) and pass complete lines on;
 *   - detect that it went down: exited or killed (waitpid WNOHANG), closed
 *     its stdout, or hung (no line for hung_ns; children send a heartbeat
 *     every second), in which case it is killed (SIGKILL) and reaped;
 *   - schedule the restart with exponential backoff: min, 2*min, 4*min, ...
 *     capped at max; the sequence starts again once a child has stayed up for
 *     stable_ns.
 *
 * The caller is told about every change through callbacks and does the
 * logging and the degraded-mode decisions. */
#ifndef SUPERVISOR_H
#define SUPERVISOR_H

#include "ipc.h"

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#define SUP_MAX_ARGS 16

typedef struct {
    uint64_t backoff_min_ns; /* default 1 s */
    uint64_t backoff_max_ns; /* default 60 s */
    uint64_t stable_ns;      /* default 60 s */
    uint64_t hung_ns;        /* default 5 s */
} sup_params;

void sup_params_default(sup_params *p);
/* Delay before restart number `failures` (1 = first failure in a row). */
uint64_t sup_backoff_ns(const sup_params *p, unsigned failures);

typedef enum {
    SUP_STARTED,      /* process created (pid set) */
    SUP_UP,           /* it said hello: working */
    SUP_DOWN,         /* it went down; reason and restart delay set */
    SUP_START_FAILED, /* could not be started at all (exec error) */
} sup_change;

typedef struct {
    char        name[16];
    char       *argv[SUP_MAX_ARGS + 1];
    sup_params  p;
    bool        running;  /* a process exists (pid valid) */
    bool        up;       /* running and said hello */
    pid_t       pid;
    pid_t       last_pid;  /* pid of the latest process (kept after it is gone) */
    int         to_fd, from_fd;
    ipc_reader  rd;
    bool        eof;
    uint64_t    started_ns, up_ns, last_msg_ns, restart_at_ns, delay_ns;
    unsigned    failures;      /* consecutive failures (backoff exponent) */
    uint64_t    starts, downs; /* totals */
    char        err_reason[32];/* last "err <reason>" line from the child */
    char        reason[64];    /* why it last went down */
} sup_child;

typedef struct {
    void (*on_line)(void *ctx, sup_child *c, const char *line, uint64_t now_ns);
    void (*on_change)(void *ctx, sup_child *c, sup_change what, uint64_t now_ns);
    void *ctx;
} sup_callbacks;

/* argv is copied (the strings must outlive the child struct). The first start
 * happens at the first sup_service call. */
void sup_child_init(sup_child *c, const char *name, char *const argv[], const sup_params *p,
                    uint64_t now_ns);
void sup_service(sup_child *c, uint64_t now_ns, const sup_callbacks *cb);
/* The fd to poll() for input, or -1. */
int sup_fd(const sup_child *c);
/* Writes one command line; dropped (returns -1) if the child is not running
 * or its pipe is full or closed. */
int sup_send(sup_child *c, const char *line);
/* Sends SIGKILL now (fault injection, tests); the next sup_service reaps it. */
int sup_kill(sup_child *c);
/* Orderly stop: close its stdin (the child exits on EOF), wait up to grace_ns,
 * then SIGKILL; always reaps. */
void sup_stop(sup_child *c, uint64_t grace_ns);

#endif
