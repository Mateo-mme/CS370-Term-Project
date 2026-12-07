#include "proc.h"

#include "mono_clock.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define POLL_STEP_NS 20000000ULL /* 20 ms between waitpid(WNOHANG) checks */

static int set_cloexec(int fd)
{
    int fl = fcntl(fd, F_GETFD);
    return (fl < 0 || fcntl(fd, F_SETFD, fl | FD_CLOEXEC) < 0) ? -1 : 0;
}

static void close_keep_errno(int fd)
{
    int e = errno;
    close(fd);
    errno = e;
}

/* in_fd/out_fd < 0: /dev/null. err_fd < 0: same as stdout. */
static int spawn_io(char *const argv[], int in_fd, int out_fd, int err_fd, pid_t *pid,
                    int *exec_err)
{
    *pid = -1;
    *exec_err = 0;
    if (!argv || !argv[0]) {
        *exec_err = EINVAL;
        return -1;
    }

    /* Error pipe: both ends close on exec, so a successful exec closes the
     * write end and the parent's read() returns 0. */
    int ep[2];
    if (pipe(ep) != 0) {
        *exec_err = errno;
        return -1;
    }
    if (set_cloexec(ep[0]) != 0 || set_cloexec(ep[1]) != 0) {
        *exec_err = errno;
        close(ep[0]);
        close(ep[1]);
        return -1;
    }
    int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull < 0) {
        *exec_err = errno;
        close(ep[0]);
        close(ep[1]);
        return -1;
    }

    pid_t child = fork();
    if (child < 0) {
        *exec_err = errno;
        close(ep[0]);
        close(ep[1]);
        close(devnull);
        return -1;
    }

    if (child == 0) {
        /* Child: only async-signal-safe calls until exec. dup2 clears
         * FD_CLOEXEC on the new descriptors 0, 1 and 2. */
        int in = in_fd >= 0 ? in_fd : devnull;
        int out = out_fd >= 0 ? out_fd : devnull;
        int err = err_fd >= 0 ? err_fd : out;
        setpgid(0, 0);
        if (dup2(in, STDIN_FILENO) < 0 || dup2(out, STDOUT_FILENO) < 0 ||
            (err != STDERR_FILENO && dup2(err, STDERR_FILENO) < 0)) {
            int e = errno;
            ssize_t w = write(ep[1], &e, sizeof e);
            (void)w;
            _exit(127);
        }
        execvp(argv[0], argv);
        int e = errno;
        ssize_t w = write(ep[1], &e, sizeof e);
        (void)w;
        _exit(127);
    }

    /* Parent. */
    close(ep[1]);
    close(devnull);
    int child_errno = 0;
    ssize_t n;
    do
        n = read(ep[0], &child_errno, sizeof child_errno);
    while (n < 0 && errno == EINTR);
    close(ep[0]);

    if (n == (ssize_t)sizeof child_errno) {
        /* exec failed: reap the child (it already called _exit). */
        int st;
        while (waitpid(child, &st, 0) < 0 && errno == EINTR)
            ;
        *exec_err = child_errno;
        return -1;
    }
    *pid = child;
    return 0;
}

static void decode_status(int st, proc_outcome *out)
{
    if (WIFEXITED(st)) {
        out->exited = true;
        out->exit_code = WEXITSTATUS(st);
    } else if (WIFSIGNALED(st)) {
        out->signaled = true;
        out->term_sig = WTERMSIG(st);
    }
}

int proc_poll(pid_t pid, proc_outcome *out)
{
    *out = (proc_outcome){0};
    int st;
    pid_t r;
    do
        r = waitpid(pid, &st, WNOHANG);
    while (r < 0 && errno == EINTR);
    if (r < 0)
        return -1;
    if (r == 0)
        return 0;
    decode_status(st, out);
    return 1;
}

int proc_wait(pid_t pid, uint64_t deadline_ns, uint64_t grace_ns,
              volatile sig_atomic_t *stop, proc_outcome *out)
{
    mono_clock clk = mono_clock_real();
    *out = (proc_outcome){0};
    bool sent_int = false;
    uint64_t kill_at = 0;

    for (;;) {
        int st;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            decode_status(st, out);
            return 0;
        }
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }

        uint64_t now = clk.now(clk.ctx);
        bool stop_now = stop && *stop;
        if (!sent_int && (stop_now || now >= deadline_ns)) {
            if (stop_now)
                out->interrupted = true;
            else
                out->timed_out = true;
            kill(pid, SIGINT); /* rpicam-vid finishes the file and exits on SIGINT */
            sent_int = true;
            kill_at = now + grace_ns;
        } else if (sent_int && !out->killed && now >= kill_at) {
            kill(pid, SIGKILL); /* cannot be caught: the child will exit */
            out->killed = true;
        }
        /* An EINTR here (e.g. Ctrl-C) just ends the nap early. */
        clk.sleep_until(clk.ctx, clk.now(clk.ctx) + POLL_STEP_NS);
    }
}

int proc_capture(char *const argv[], char *buf, size_t cap, uint64_t timeout_ns,
                 proc_outcome *out, int *exec_err)
{
    mono_clock clk = mono_clock_real();
    *out = (proc_outcome){0};
    *exec_err = 0;
    if (!buf || cap == 0) {
        *exec_err = EINVAL;
        return -1;
    }
    buf[0] = '\0';

    int op[2];
    if (pipe(op) != 0) {
        *exec_err = errno;
        return -1;
    }
    if (set_cloexec(op[0]) != 0 || set_cloexec(op[1]) != 0) {
        *exec_err = errno;
        close(op[0]);
        close(op[1]);
        return -1;
    }

    pid_t pid;
    int rc = proc_spawn(argv, op[1], &pid, exec_err);
    close(op[1]); /* the child holds its own copy; EOF arrives when it exits */
    if (rc != 0) {
        close(op[0]);
        return -1;
    }

    uint64_t deadline = clk.now(clk.ctx) + timeout_ns;
    size_t used = 0;
    for (;;) {
        uint64_t now = clk.now(clk.ctx);
        if (now >= deadline)
            break;
        uint64_t left_ms = (deadline - now) / 1000000ULL + 1;
        struct pollfd pfd = {.fd = op[0], .events = POLLIN};
        int pr = poll(&pfd, 1, left_ms > 1000 ? 1000 : (int)left_ms);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0)
            continue;
        char scratch[512];
        char *dst = used + 1 < cap ? buf + used : scratch;
        size_t room = used + 1 < cap ? cap - 1 - used : sizeof scratch;
        ssize_t n = read(op[0], dst, room);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break; /* EOF: the child closed its output (normally: exited) */
        if (dst == buf + used)
            used += (size_t)n;
    }
    buf[used] = '\0';
    close_keep_errno(op[0]);

    /* If we left the loop on the deadline, this sends SIGINT right away. */
    if (proc_wait(pid, deadline, 1000000000ULL, NULL, out) != 0) {
        *exec_err = errno;
        return -1;
    }
    return 0;
}

int proc_spawn(char *const argv[], int out_fd, pid_t *pid, int *exec_err)
{
    return spawn_io(argv, -1, out_fd, -1, pid, exec_err);
}

int proc_spawn_piped(char *const argv[], pid_t *pid, int *to_child, int *from_child,
                     int *exec_err)
{
    *to_child = *from_child = -1;
    int in[2], out[2];
    if (pipe(in) != 0) {
        *pid = -1;
        *exec_err = errno;
        return -1;
    }
    if (pipe(out) != 0) {
        *pid = -1;
        *exec_err = errno;
        close(in[0]);
        close(in[1]);
        return -1;
    }
    /* All four ends close on exec; dup2 in the child clears the flag on 0/1. */
    for (int i = 0; i < 2; i++) {
        if (set_cloexec(in[i]) != 0 || set_cloexec(out[i]) != 0) {
            *pid = -1;
            *exec_err = errno;
            close(in[0]), close(in[1]), close(out[0]), close(out[1]);
            return -1;
        }
    }
    int rc = spawn_io(argv, in[0], out[1], STDERR_FILENO, pid, exec_err);
    close(in[0]);
    close(out[1]);
    if (rc != 0) {
        close(in[1]);
        close(out[0]);
        return -1;
    }
    *to_child = in[1];
    *from_child = out[0];
    return 0;
}
