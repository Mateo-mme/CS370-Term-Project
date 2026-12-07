#include "supervisor.h"

#include "proc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define S_NS 1000000000ULL

void sup_params_default(sup_params *p)
{
    *p = (sup_params){
        .backoff_min_ns = 1 * S_NS,
        .backoff_max_ns = 60 * S_NS,
        .stable_ns = 60 * S_NS,
        .hung_ns = 5 * S_NS,
    };
}

uint64_t sup_backoff_ns(const sup_params *p, unsigned failures)
{
    uint64_t d = p->backoff_min_ns;
    for (unsigned i = 1; i < failures && d < p->backoff_max_ns; i++)
        d *= 2;
    return d < p->backoff_max_ns ? d : p->backoff_max_ns;
}

void sup_child_init(sup_child *c, const char *name, char *const argv[], const sup_params *p,
                    uint64_t now_ns)
{
    memset(c, 0, sizeof *c);
    snprintf(c->name, sizeof c->name, "%s", name);
    for (int i = 0; i < SUP_MAX_ARGS && argv[i]; i++)
        c->argv[i] = argv[i];
    c->p = *p;
    c->pid = -1;
    c->to_fd = c->from_fd = -1;
    c->restart_at_ns = now_ns;
}

int sup_fd(const sup_child *c)
{
    return c->running ? c->from_fd : -1;
}

static void notify(const sup_callbacks *cb, sup_child *c, sup_change w, uint64_t now)
{
    if (cb && cb->on_change)
        cb->on_change(cb->ctx, c, w, now);
}

static void close_fds(sup_child *c)
{
    if (c->to_fd >= 0)
        close(c->to_fd);
    if (c->from_fd >= 0)
        close(c->from_fd);
    c->to_fd = c->from_fd = -1;
}

/* The process is gone (already reaped): record why and schedule a restart. */
static void went_down(sup_child *c, uint64_t now, const char *reason, const sup_callbacks *cb)
{
    close_fds(c);
    c->running = c->up = false;
    c->pid = -1;
    c->downs++;
    if (c->up_ns && now >= c->up_ns + c->p.stable_ns)
        c->failures = 0; /* it had been fine for a while: start the backoff over */
    c->failures++;
    c->delay_ns = sup_backoff_ns(&c->p, c->failures);
    c->restart_at_ns = now + c->delay_ns;
    if (c->err_reason[0])
        snprintf(c->reason, sizeof c->reason, "%s(%s)", reason, c->err_reason);
    else
        snprintf(c->reason, sizeof c->reason, "%s", reason);
    notify(cb, c, SUP_DOWN, now);
}

static void reason_from_status(int st, char *buf, size_t n)
{
    if (WIFEXITED(st))
        snprintf(buf, n, "exit:%d", WEXITSTATUS(st));
    else if (WIFSIGNALED(st))
        snprintf(buf, n, "signal:%d", WTERMSIG(st));
    else
        snprintf(buf, n, "unknown");
}

/* Blocking reap after SIGKILL (prompt: the kernel kills it right away). */
static int reap(pid_t pid)
{
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    return st;
}

static void start(sup_child *c, uint64_t now, const sup_callbacks *cb)
{
    int exec_err;
    c->starts++;
    c->err_reason[0] = '\0';
    c->eof = false;
    c->up_ns = 0;
    ipc_reader_init(&c->rd);
    if (proc_spawn_piped(c->argv, &c->pid, &c->to_fd, &c->from_fd, &exec_err) != 0) {
        snprintf(c->reason, sizeof c->reason, "exec:%s", strerror(exec_err));
        notify(cb, c, SUP_START_FAILED, now);
        c->running = true; /* so went_down does the bookkeeping */
        char why[64];
        snprintf(why, sizeof why, "%s", c->reason);
        went_down(c, now, why, cb);
        return;
    }
    c->last_pid = c->pid;
    fcntl(c->from_fd, F_SETFL, fcntl(c->from_fd, F_GETFL) | O_NONBLOCK);
    fcntl(c->to_fd, F_SETFL, fcntl(c->to_fd, F_GETFL) | O_NONBLOCK);
    c->running = true;
    c->up = false;
    c->started_ns = c->last_msg_ns = now;
    notify(cb, c, SUP_STARTED, now);
}

static void read_lines(sup_child *c, uint64_t now, const sup_callbacks *cb)
{
    char buf[1024];
    for (;;) {
        ssize_t r = read(c->from_fd, buf, sizeof buf);
        if (r > 0) {
            ipc_reader_feed(&c->rd, buf, (size_t)r);
            char line[IPC_LINE_MAX + 1];
            while (ipc_reader_next(&c->rd, line, sizeof line)) {
                c->last_msg_ns = now;
                if (strncmp(line, "hello ", 6) == 0 && !c->up) {
                    c->up = true;
                    c->up_ns = now;
                    notify(cb, c, SUP_UP, now);
                } else if (strncmp(line, "err ", 4) == 0) {
                    ipc_msg m;
                    if (ipc_parse(line, &m) == IPC_ERR)
                        snprintf(c->err_reason, sizeof c->err_reason, "%s", m.reason);
                }
                if (cb && cb->on_line)
                    cb->on_line(cb->ctx, c, line, now);
                if (!c->running)
                    return; /* a callback stopped it */
            }
            continue;
        }
        if (r == 0) {
            c->eof = true;
            return;
        }
        if (errno == EINTR)
            continue;
        return; /* EAGAIN: nothing more for now */
    }
}

void sup_service(sup_child *c, uint64_t now, const sup_callbacks *cb)
{
    if (!c->running) {
        if (now >= c->restart_at_ns)
            start(c, now, cb);
        return;
    }
    read_lines(c, now, cb);
    if (!c->running)
        return;

    int st;
    pid_t r = waitpid(c->pid, &st, WNOHANG);
    if (r == c->pid) {
        read_lines(c, now, cb); /* last words, e.g. "err gpio_unavailable" */
        char why[48];
        reason_from_status(st, why, sizeof why);
        went_down(c, now, why, cb);
        return;
    }
    if (c->eof) {
        /* stdout closed: normally the process is exiting. Give it a moment so
         * the real exit status is logged (closing stdout and _exit race). */
        struct timespec nap = {0, 10000000L};
        for (int i = 0; i < 20; i++) {
            if (waitpid(c->pid, &st, WNOHANG) == c->pid) {
                char why[48];
                reason_from_status(st, why, sizeof why);
                went_down(c, now, why, cb);
                return;
            }
            nanosleep(&nap, NULL);
        }
        /* Still alive without a stdout: it can no longer report; replace it. */
        kill(c->pid, SIGKILL);
        reap(c->pid);
        went_down(c, now, "closed_stdout", cb);
        return;
    }
    if (now >= c->last_msg_ns + c->p.hung_ns) {
        kill(c->pid, SIGKILL);
        reap(c->pid);
        went_down(c, now, c->up ? "hung" : "no_hello", cb);
    }
}

int sup_send(sup_child *c, const char *line)
{
    if (!c->running || c->to_fd < 0)
        return -1;
    size_t n = strlen(line);
    ssize_t w;
    do
        w = write(c->to_fd, line, n);
    while (w < 0 && errno == EINTR);
    return w == (ssize_t)n ? 0 : -1; /* EAGAIN/EPIPE: dropped; liveness checks catch a dead child */
}

int sup_kill(sup_child *c)
{
    if (!c->running || c->pid <= 0)
        return -1;
    return kill(c->pid, SIGKILL);
}

void sup_stop(sup_child *c, uint64_t grace_ns)
{
    if (!c->running)
        return;
    if (c->to_fd >= 0) {
        close(c->to_fd); /* EOF on its stdin: the child exits */
        c->to_fd = -1;
    }
    struct timespec nap = {0, 10000000L};
    for (uint64_t waited = 0; waited < grace_ns; waited += 10000000ULL) {
        int st;
        if (waitpid(c->pid, &st, WNOHANG) == c->pid)
            goto reaped;
        nanosleep(&nap, NULL);
    }
    kill(c->pid, SIGKILL);
    reap(c->pid);
reaped:
    close_fds(c);
    c->running = c->up = false;
    c->pid = -1;
}
