#include "investigate.h"

#include "csv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void inv_params_default(inv_params *p)
{
    *p = (inv_params){
        .min_cm = 20.0, .alert_cm = 200.0, .confirm = 2, .cooldown_ns = 30000000000ULL};
}

void inv_policy_init(inv_policy *s, const inv_params *p)
{
    *s = (inv_policy){.p = *p};
    if (s->p.confirm == 0)
        s->p.confirm = 1;
}

const char *inv_mode_name(inv_mode m)
{
    switch (m) {
    case INV_BOTH: return "both";
    case INV_DISTANCE_ONLY: return "distance_only";
    case INV_MOTION_ONLY: return "motion_only";
    case INV_NONE: return "none";
    }
    return "?";
}

void inv_set_mode(inv_policy *s, inv_mode m)
{
    if (s->mode == m)
        return;
    s->mode = m;
    s->count = 0;
    s->episode_done = false;
    s->motion = false; /* unknown until the next motion_start */
}

static bool may_start(const inv_policy *s, uint64_t t)
{
    return !s->busy && !(s->have_done && t < s->last_done_ns + s->p.cooldown_ns);
}

static bool start(inv_policy *s, inv_trigger *out, inv_trigger t)
{
    s->busy = true;
    s->episode_done = true;
    t.mode = s->mode;
    *out = t;
    return true;
}

static bool in_band(const inv_policy *s, const event_record *r)
{
    return r->echo_ok && r->distance_cm >= s->p.min_cm && r->distance_cm <= s->p.alert_cm;
}

/* PIR unavailable: an "episode" is a run of consecutive in-band readings. */
static bool on_event_distance_only(inv_policy *s, const event_record *r, inv_trigger *out)
{
    if (r->kind != EV_DISTANCE)
        return false;
    if (!in_band(s, r)) {
        s->count = 0;
        s->episode_done = false; /* the object left: a later one is a new episode */
        return false;
    }
    if (s->count++ == 0)
        s->motion_ns = r->t_mono_ns;
    if (s->count < s->p.confirm || s->episode_done || !may_start(s, r->t_mono_ns))
        return false;
    return start(s, out, (inv_trigger){.t_motion_ns = s->motion_ns, .t_trigger_ns = r->t_mono_ns,
                                       .distance_cm = r->distance_cm, .readings = s->count});
}

/* HC-SR04 unavailable: each motion_start may start one investigation. */
static bool on_event_motion_only(inv_policy *s, const event_record *r, inv_trigger *out)
{
    if (r->kind == EV_MOTION_END)
        s->motion = false;
    if (r->kind != EV_MOTION_START)
        return false;
    s->motion = true;
    s->motion_ns = r->t_mono_ns;
    if (!may_start(s, r->t_mono_ns))
        return false;
    return start(s, out, (inv_trigger){.t_motion_ns = r->t_mono_ns, .t_trigger_ns = r->t_mono_ns,
                                       .distance_cm = -1, .readings = 0});
}

bool inv_on_event(inv_policy *s, const event_record *r, inv_trigger *out)
{
    if (s->mode == INV_NONE)
        return false;
    if (s->mode == INV_DISTANCE_ONLY)
        return on_event_distance_only(s, r, out);
    if (s->mode == INV_MOTION_ONLY)
        return on_event_motion_only(s, r, out);

    switch (r->kind) {
    case EV_MOTION_START:
        s->motion = true;
        s->episode_done = false;
        s->count = 0;
        s->motion_ns = r->t_mono_ns;
        return false;
    case EV_MOTION_END:
        s->motion = false;
        s->count = 0;
        return false;
    case EV_THREAT: /* a copy of a distance event; already counted */
        return false;
    case EV_DISTANCE:
        break;
    }

    if (!s->motion || !in_band(s, r)) {
        s->count = 0;
        return false;
    }
    s->count++;
    if (s->count < s->p.confirm || s->episode_done || !may_start(s, r->t_mono_ns))
        return false;
    return start(s, out, (inv_trigger){.t_motion_ns = s->motion_ns, .t_trigger_ns = r->t_mono_ns,
                                       .distance_cm = r->distance_cm, .readings = s->count});
}

void inv_on_done(inv_policy *s, uint64_t now_ns)
{
    s->busy = false;
    s->have_done = true;
    s->last_done_ns = now_ns;
}

/* ---------- worker result ---------- */

static void copy_str(char *dst, size_t n, const char *src, size_t len)
{
    if (len >= n)
        len = n - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

int inv_parse_result(const char *text, inv_worker_result *out)
{
    *out = (inv_worker_result){0};
    int found = 0;
    for (const char *line = text; line && *line;) {
        const char *end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        if (len && line[len - 1] == '\r')
            len--;
        const char *eq = memchr(line, '=', len);
        if (strncmp(line, "result.", 7) == 0 && eq) {
            const char *key = line + 7;
            size_t klen = (size_t)(eq - key), vlen = len - (size_t)(eq + 1 - line);
            const char *val = eq + 1;
            char num[64];
            copy_str(num, sizeof num, val, vlen);
#define KEY(k) (klen == strlen(k) && strncmp(key, k, klen) == 0)
            if (KEY("status")) {
                copy_str(out->status, sizeof out->status, val, vlen);
                found++;
            } else if (KEY("verdict")) {
                copy_str(out->verdict, sizeof out->verdict, val, vlen);
                found++;
            } else if (KEY("rule")) {
                copy_str(out->rule, sizeof out->rule, val, vlen);
                found++;
            } else if (KEY("video")) {
                copy_str(out->video, sizeof out->video, val, vlen);
                found++;
            } else if (KEY("frames_dir")) {
                copy_str(out->frames_dir, sizeof out->frames_dir, val, vlen);
                found++;
            } else if (KEY("n_frames")) {
                out->n_frames = strtol(num, NULL, 10);
                found++;
            } else if (KEY("n_fg")) {
                out->n_fg = strtol(num, NULL, 10);
                found++;
            } else if (KEY("mean_fg")) {
                out->mean_fg = strtod(num, NULL);
                found++;
            } else if (KEY("max_fg")) {
                out->max_fg = strtod(num, NULL);
                found++;
            }
#undef KEY
        }
        line = end ? end + 1 : NULL;
    }
    return found;
}

/* ---------- unified row ---------- */

int inv_format_row(char *dst, size_t n, const inv_row *r)
{
    char wall[48], id[160], status[48], verdict[48], rule[112], video[1100], frames[1100],
        log[1100];
    if (csv_format_wall_time(wall, sizeof wall, r->t_trigger_wall) < 0 ||
        csv_escape_field(id, sizeof id, r->inv_id ? r->inv_id : "") < 0 ||
        csv_escape_field(status, sizeof status, r->status ? r->status : "") < 0 ||
        csv_escape_field(verdict, sizeof verdict, r->w.verdict) < 0 ||
        csv_escape_field(rule, sizeof rule, r->w.rule) < 0 ||
        csv_escape_field(video, sizeof video, r->w.video) < 0 ||
        csv_escape_field(frames, sizeof frames, r->w.frames_dir) < 0 ||
        csv_escape_field(log, sizeof log, r->log ? r->log : "") < 0)
        return -1;

    char spawn[32] = "", exit_code[16] = "", stats[160] = "", dist[32] = "";
    if (r->trig.distance_cm >= 0)
        snprintf(dist, sizeof dist, "%.2f", r->trig.distance_cm);
    if (r->spawn_latency_ms >= 0)
        snprintf(spawn, sizeof spawn, "%.1f", r->spawn_latency_ms);
    if (r->worker_exit >= 0)
        snprintf(exit_code, sizeof exit_code, "%d", r->worker_exit);
    if (r->w.verdict[0])
        snprintf(stats, sizeof stats, "%ld,%ld,%.4f,%.4f", r->w.n_frames, r->w.n_fg,
                 r->w.mean_fg, r->w.max_fg);
    else
        snprintf(stats, sizeof stats, ",,,");

    int k = snprintf(dst, n, "%llu,%s,%llu,%llu,%s,%s,%u,%s,%.1f,%s,%s,%s,%s,%s,%s,%s,%s\n",
                     (unsigned long long)r->event_id, id,
                     (unsigned long long)r->trig.t_motion_ns,
                     (unsigned long long)r->trig.t_trigger_ns, wall, dist,
                     r->trig.readings, spawn, r->total_ms, status, exit_code, verdict, rule,
                     stats, video, frames, log);
    return (k < 0 || (size_t)k >= n) ? -1 : k;
}

int inv_split_prefix(char *line, char **fields, int max_fields)
{
    int n = 0;
    char *p = line;
    while (n < max_fields) {
        fields[n++] = p;
        size_t len = strcspn(p, ",\r\n");
        bool more = p[len] == ',';
        p[len] = '\0';
        if (!more)
            break;
        p += len + 1;
    }
    return n;
}
