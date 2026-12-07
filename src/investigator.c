#include "investigator.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define LOG_READ_MAX (64 * 1024)

static int write_all(int fd, const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        s += w;
        n -= (size_t)w;
    }
    return 0;
}

/* Checks the header of an existing results file and finds its largest
 * event_id. Returns 0 (also if the file does not exist or is empty), -1 with
 * errno, or INV_OPEN_OLD_FORMAT. */
static int scan_existing(const char *path, uint64_t *max_id)
{
    *max_id = 0;
    FILE *f = fopen(path, "r");
    if (!f)
        return errno == ENOENT ? 0 : -1;
    char *line = NULL;
    size_t cap = 0;
    ssize_t len;
    int rc = 0;
    bool first = true;
    while ((len = getline(&line, &cap, f)) >= 0) {
        if (first) {
            first = false;
            if (strcmp(line, INV_CSV_HEADER) != 0) {
                rc = INV_OPEN_OLD_FORMAT;
                break;
            }
            continue;
        }
        char *fields[1];
        if (inv_split_prefix(line, fields, 1) == 1) {
            char *end;
            errno = 0;
            unsigned long long id = strtoull(fields[0], &end, 10);
            if (!errno && end != fields[0] && *end == '\0' && id > *max_id)
                *max_id = id; /* a torn last line or garbage is skipped */
        }
    }
    if (rc == 0 && ferror(f))
        rc = -1;
    free(line);
    fclose(f);
    return rc;
}

int inv_runner_open(inv_runner *r, const inv_runner_config *c)
{
    *r = (inv_runner){.c = *c, .csv_fd = -1, .pid = -1, .real = mono_clock_real()};
    uint64_t max_id;
    int rc = scan_existing(c->out_csv, &max_id);
    if (rc != 0)
        return rc;
    r->next_event_id = max_id + 1;
    int fd = open(c->out_csv, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0)
        return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 ||
        (st.st_size == 0 && (write_all(fd, INV_CSV_HEADER, strlen(INV_CSV_HEADER)) != 0 ||
                             fsync(fd) != 0))) {
        int e = errno;
        close(fd);
        errno = e;
        return -1;
    }
    r->csv_fd = fd;
    return 0;
}

bool inv_runner_busy(const inv_runner *r)
{
    return r->busy;
}

static uint64_t pnow(const inv_runner *r)
{
    return r->c.clk->now(r->c.clk->ctx);
}

static double ms_between(uint64_t from, uint64_t to)
{
    return to >= from ? (double)(to - from) / 1e6 : -(double)(from - to) / 1e6;
}

/* Wall time of the trigger: the wall clock now, minus how long ago (on the
 * pipeline clock) the triggering echo was. */
static struct timespec wall_at(const inv_runner *r, uint64_t mono_then)
{
    struct timespec w;
    r->c.clk->wall(r->c.clk->ctx, &w);
    uint64_t now = pnow(r);
    uint64_t ago = now > mono_then ? now - mono_then : 0;
    int64_t ns = (int64_t)w.tv_sec * 1000000000LL + w.tv_nsec - (int64_t)ago;
    w.tv_sec = (time_t)(ns / 1000000000LL);
    w.tv_nsec = (long)(ns % 1000000000LL);
    return w;
}

static void write_row(inv_runner *r, const char *status, int worker_exit,
                      const inv_worker_result *w, double spawn_ms)
{
    inv_row row = {
        .event_id = r->next_event_id++,
        .inv_id = r->id,
        .trig = r->trig,
        .t_trigger_wall = r->wall_trigger,
        .spawn_latency_ms = spawn_ms,
        .total_ms = ms_between(r->trig.t_trigger_ns, pnow(r)),
        .status = status,
        .worker_exit = worker_exit,
        .log = r->log_path,
    };
    if (w)
        row.w = *w;
    char buf[8192];
    int k = inv_format_row(buf, sizeof buf, &row);
    bool stored = k >= 0 && write_all(r->csv_fd, buf, (size_t)k) == 0 && fsync(r->csv_fd) == 0;
    if (!stored) {
        if (r->stats.write_errors++ == 0)
            perror("investigations csv");
    } else {
        fprintf(stderr,
                "crop_guard: investigation %s (event_id %llu): status=%s verdict=%s distance_cm=%.1f\n",
                r->id, (unsigned long long)row.event_id, status,
                w && w->verdict[0] ? w->verdict : "-", r->trig.distance_cm);
    }
    if (r->c.on_done)
        r->c.on_done(r->c.on_done_ctx, &row, stored);
}

/* Creates <log_dir>/<id>.log exclusively; picks the id. Returns the fd or -1. */
static int open_log(inv_runner *r)
{
    struct tm tm;
    time_t now = r->wall_trigger.tv_sec;
    localtime_r(&now, &tm);
    char stamp[32];
    strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%S", &tm);
    for (int tries = 0; tries < 1000; tries++) {
        unsigned seq = r->seq++;
        snprintf(r->id, sizeof r->id, "inv_%s_%03u", stamp, seq % 1000);
        int k = snprintf(r->log_path, sizeof r->log_path, "%s/%s.log", r->c.log_dir, r->id);
        if (k < 0 || (size_t)k >= sizeof r->log_path) {
            errno = ENAMETOOLONG;
            return -1;
        }
        int fd = open(r->log_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0 || errno != EEXIST)
            return fd;
    }
    errno = EEXIST;
    return -1;
}

int inv_runner_start(inv_runner *r, const inv_trigger *t)
{
    if (r->busy)
        return -1;
    r->trig = *t;
    r->wall_trigger = wall_at(r, t->t_trigger_ns);
    r->sent_int = r->sent_kill = r->timed_out = r->interrupted = false;
    r->stats.started++;

    int log_fd = open_log(r);
    if (log_fd < 0) {
        fprintf(stderr, "crop_guard: investigation log in %s: %s\n", r->c.log_dir,
                strerror(errno));
        r->log_path[0] = '\0';
        if (!r->id[0])
            snprintf(r->id, sizeof r->id, "inv_nolog_%u", r->seq++);
        r->stats.spawn_errors++;
        write_row(r, "spawn_error", -1, NULL, -1);
        return -1;
    }

    char clip[32];
    snprintf(clip, sizeof clip, "--clip-s=%u", r->c.clip_s);
    char *argv[INV_MAX_EXTRA_ARGS + 4];
    size_t a = 0;
    argv[a++] = (char *)r->c.worker;
    argv[a++] = clip;
    for (size_t i = 0; i < INV_MAX_EXTRA_ARGS && r->c.extra_args[i]; i++)
        argv[a++] = (char *)r->c.extra_args[i];
    argv[a] = NULL;

    int exec_err;
    pid_t pid;
    int rc = proc_spawn(argv, log_fd, &pid, &exec_err);
    close(log_fd);
    if (rc != 0) {
        fprintf(stderr, "crop_guard: cannot start %s: %s\n", r->c.worker, strerror(exec_err));
        r->stats.spawn_errors++;
        write_row(r, "spawn_error", -1, NULL, -1);
        return -1;
    }
    r->pid = pid;
    r->busy = true;
    r->t_spawn = pnow(r);
    r->deadline = r->real.now(r->real.ctx) + r->c.timeout_ns;
    fprintf(stderr, "crop_guard: investigation %s started (distance %.1f cm, %u readings), log %s\n",
            r->id, t->distance_cm, t->readings, r->log_path);
    return 0;
}

static char *read_log(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    char *buf = malloc(LOG_READ_MAX + 1);
    size_t n = buf ? fread(buf, 1, LOG_READ_MAX, f) : 0;
    fclose(f);
    if (buf)
        buf[n] = '\0';
    return buf;
}

static void complete(inv_runner *r, const proc_outcome *o)
{
    inv_worker_result w;
    char *text = read_log(r->log_path);
    int keys = text ? inv_parse_result(text, &w) : 0;
    free(text);
    if (!keys)
        w = (inv_worker_result){0};

    const char *status;
    if (r->interrupted)
        status = "interrupted";
    else if (r->timed_out)
        status = "timeout";
    else if (o->signaled)
        status = "crashed";
    else {
        switch (o->exit_code) {
        case 0: status = w.status[0] ? w.status : "bad_output"; break;
        case 1: status = "args_error"; break;
        case 2: status = "camera_error"; break;
        case 3: status = "frames_error"; break;
        case 4: status = "features_error"; break;
        case 5: status = "interrupted"; break;
        default: status = "worker_error"; break;
        }
    }
    char status_buf[sizeof w.status];
    snprintf(status_buf, sizeof status_buf, "%s", status); /* w may be the source */
    r->busy = false;
    r->pid = -1;
    r->stats.finished++;
    write_row(r, status_buf, o->exited ? o->exit_code : -1, keys ? &w : NULL,
              ms_between(r->trig.t_trigger_ns, r->t_spawn));
}

bool inv_runner_poll(inv_runner *r)
{
    if (!r->busy)
        return false;
    proc_outcome o;
    int rc = proc_poll(r->pid, &o);
    if (rc == 1) {
        complete(r, &o);
        return true;
    }
    if (rc < 0) { /* ECHILD: someone else reaped it; record what we know */
        o = (proc_outcome){.signaled = true};
        complete(r, &o);
        return true;
    }
    uint64_t now = r->real.now(r->real.ctx);
    if (!r->sent_int && now >= r->deadline) {
        r->timed_out = true;
        r->sent_int = true;
        r->kill_at = now + r->c.grace_ns;
        kill(r->pid, SIGINT);
    } else if (r->sent_int && !r->sent_kill && now >= r->kill_at) {
        r->sent_kill = true;
        kill(r->pid, SIGKILL);
    }
    return false;
}

void inv_runner_finish(inv_runner *r, volatile sig_atomic_t *stop)
{
    while (r->busy) {
        if (stop && *stop && !r->sent_int) {
            r->interrupted = true;
            r->sent_int = true;
            r->kill_at = r->real.now(r->real.ctx) + r->c.grace_ns;
            kill(r->pid, SIGINT);
        }
        if (inv_runner_poll(r))
            break;
        r->real.sleep_until(r->real.ctx, r->real.now(r->real.ctx) + 20000000ULL);
    }
}

void inv_runner_close(inv_runner *r)
{
    if (r->csv_fd >= 0)
        close(r->csv_fd);
    r->csv_fd = -1;
}

/* ---------- glue for pipeline_hooks ---------- */

int inv_session_open(inv_session *s, const inv_params *p, const inv_runner_config *c)
{
    *s = (inv_session){.real = mono_clock_real()};
    inv_policy_init(&s->pol, p);
    return inv_runner_open(&s->run, c);
}

void inv_session_on_event(void *ctx, const event_record *r)
{
    inv_session *s = ctx;
    inv_trigger t;
    if (!inv_on_event(&s->pol, r, &t))
        return;
    if (s->suspended && s->suspended(s->suspend_ctx)) {
        s->skipped++;
        if (s->on_skip)
            s->on_skip(s->suspend_ctx, &t);
        inv_on_done(&s->pol, r->t_mono_ns);
        return;
    }
    if (inv_runner_start(&s->run, &t) != 0)
        inv_on_done(&s->pol, pnow(&s->run)); /* already recorded as spawn_error */
}

void inv_session_on_tick(void *ctx, uint64_t now_ns)
{
    inv_session *s = ctx;
    if (!inv_runner_busy(&s->run))
        return;
    uint64_t real = s->real.now(s->real.ctx);
    if (real < s->next_poll_real)
        return;
    s->next_poll_real = real + 50000000ULL;
    if (inv_runner_poll(&s->run))
        inv_on_done(&s->pol, now_ns);
}
