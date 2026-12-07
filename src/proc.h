/* Child-process control with fork(), execvp() and waitpid(). No shell is
 * involved: arguments are passed as an argv vector, so nothing is ever parsed
 * or expanded by /bin/sh. */
#ifndef PROC_H
#define PROC_H

#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* fork + execvp(argv[0], argv). In the child: stdin is /dev/null, stdout and
 * stderr go to out_fd (or /dev/null if out_fd < 0), and the child gets its own
 * process group, so a terminal Ctrl-C reaches only the parent, which decides
 * how to stop it. An exec failure is reported back through a close-on-exec
 * pipe, so "could not exec" (return -1, *exec_err = errno, child already
 * reaped) is distinct from "exec'd and later failed".
 * Returns 0 with *pid set, or -1 with *exec_err set and *pid = -1. */
int proc_spawn(char *const argv[], int out_fd, pid_t *pid, int *exec_err);

/* Like proc_spawn, but the child's stdin and stdout are pipes to the parent
 * (*to_child: write end, *from_child: read end; both close-on-exec) and its
 * stderr is the parent's. Used for the sensor processes. */
int proc_spawn_piped(char *const argv[], pid_t *pid, int *to_child, int *from_child,
                     int *exec_err);

typedef struct {
    bool exited;      int exit_code;  /* WIFEXITED / WEXITSTATUS */
    bool signaled;    int term_sig;   /* WIFSIGNALED / WTERMSIG */
    bool timed_out;   /* we sent SIGINT because the deadline passed */
    bool killed;      /* we escalated to SIGKILL */
    bool interrupted; /* *stop became non-zero; SIGINT forwarded */
} proc_outcome;

/* Polls waitpid(WNOHANG) every 20 ms until the child exits; EINTR is retried.
 * At deadline_ns (CLOCK_MONOTONIC) or as soon as *stop is non-zero, sends
 * SIGINT; if the child is still alive grace_ns later, sends SIGKILL. Always
 * reaps the child before returning 0. Returns -1 (errno set) only if waitpid
 * itself fails, e.g. ECHILD. stop may be NULL. */
int proc_wait(pid_t pid, uint64_t deadline_ns, uint64_t grace_ns,
              volatile sig_atomic_t *stop, proc_outcome *out);

/* One non-blocking check: waitpid(pid, WNOHANG). Returns 1 if the child was
 * reaped (out->exited/signaled filled, the other flags false), 0 if it is
 * still running, -1 on error (errno set). */
int proc_poll(pid_t pid, proc_outcome *out);

/* Runs argv with stdout+stderr captured into buf (NUL-terminated, at most
 * cap-1 bytes kept; the rest is drained and discarded), with a timeout.
 * Returns 0 with *out filled, or -1 if the process could not be started
 * (*exec_err = errno). */
int proc_capture(char *const argv[], char *buf, size_t cap, uint64_t timeout_ns,
                 proc_outcome *out, int *exec_err);

#endif
