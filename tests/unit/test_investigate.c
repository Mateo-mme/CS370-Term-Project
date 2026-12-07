/* Software-only: when to investigate (both sensors), the worker's result
 * lines, and the unified result row (investigate.c). */
#include "../test_util.h"
#include "csv.h"
#include "investigate.h"

#include <string.h>

#define MS 1000000ULL
#define S  1000000000ULL

static event_record motion(bool start, uint64_t t)
{
    return (event_record){.t_mono_ns = t, .kind = start ? EV_MOTION_START : EV_MOTION_END};
}

static event_record dist(double cm, int ok, uint64_t t)
{
    return (event_record){.t_mono_ns = t, .kind = EV_DISTANCE, .distance_cm = cm, .echo_ok = ok};
}

static inv_policy fresh(void)
{
    inv_params p;
    inv_params_default(&p);
    CHECK(p.min_cm == 20 && p.alert_cm == 200 && p.confirm == 2 && p.cooldown_ns == 30 * S);
    inv_policy s;
    inv_policy_init(&s, &p);
    return s;
}

static bool feed(inv_policy *s, event_record r, inv_trigger *t)
{
    return inv_on_event(s, &r, t);
}

static void test_needs_both_sensors(void)
{
    inv_policy s = fresh();
    inv_trigger t;
    /* Close echoes without motion (e.g. --range=always): never. */
    for (int i = 0; i < 5; i++)
        CHECK(!feed(&s, dist(50, 1, (uint64_t)i * 100 * MS), &t));
    /* Motion, then one close echo: not yet; second consecutive: yes. */
    CHECK(!feed(&s, motion(true, 1 * S), &t));
    CHECK(!feed(&s, dist(50, 1, 1 * S + 100 * MS), &t));
    CHECK(feed(&s, dist(48, 1, 1 * S + 200 * MS), &t));
    CHECK(t.t_motion_ns == 1 * S && t.t_trigger_ns == 1 * S + 200 * MS);
    CHECK(t.distance_cm == 48 && t.readings == 2);
    CHECK(s.busy);
}

static void test_count_resets(void)
{
    inv_trigger t;
    struct { double cm; int ok; } breakers[] = {
        {250, 1},  /* beyond alert_cm */
        {10, 1},   /* below min_cm */
        {-1, 0},   /* timeout */
        {410, 0},  /* invalid (out of range) */
    };
    for (size_t i = 0; i < sizeof breakers / sizeof breakers[0]; i++) {
        inv_policy s = fresh();
        feed(&s, motion(true, 0), &t);
        CHECK(!feed(&s, dist(60, 1, 100 * MS), &t));
        CHECK(!feed(&s, dist(breakers[i].cm, breakers[i].ok, 200 * MS), &t));
        CHECK(!feed(&s, dist(60, 1, 300 * MS), &t)); /* count restarted at 1 */
        CHECK(feed(&s, dist(60, 1, 400 * MS), &t) && t.readings == 2);
    }
    /* Band edges are inclusive. */
    inv_policy s = fresh();
    feed(&s, motion(true, 0), &t);
    CHECK(!feed(&s, dist(20, 1, 100 * MS), &t));
    CHECK(feed(&s, dist(200, 1, 200 * MS), &t));
    /* motion_end resets the count. */
    s = fresh();
    feed(&s, motion(true, 0), &t);
    feed(&s, dist(60, 1, 100 * MS), &t);
    feed(&s, motion(false, 150 * MS), &t);
    feed(&s, motion(true, 160 * MS), &t);
    CHECK(!feed(&s, dist(60, 1, 200 * MS), &t));
    CHECK(feed(&s, dist(60, 1, 300 * MS), &t) && t.t_motion_ns == 160 * MS);
    /* EV_THREAT copies are not counted twice. */
    s = fresh();
    feed(&s, motion(true, 0), &t);
    event_record th = dist(60, 1, 100 * MS);
    th.kind = EV_THREAT;
    CHECK(!feed(&s, dist(60, 1, 100 * MS), &t));
    CHECK(!feed(&s, th, &t));
    CHECK(s.count == 1);
}

static void test_busy_episode_cooldown(void)
{
    inv_policy s = fresh();
    inv_trigger t;
    feed(&s, motion(true, 0), &t);
    feed(&s, dist(60, 1, 100 * MS), &t);
    CHECK(feed(&s, dist(60, 1, 200 * MS), &t));
    /* Busy and same episode: no second start. */
    CHECK(!feed(&s, dist(60, 1, 300 * MS), &t));
    inv_on_done(&s, 5 * S);
    CHECK(!s.busy);
    /* Still the same episode: no. */
    CHECK(!feed(&s, dist(60, 1, 6 * S), &t));
    /* New episode inside the cooldown (done at 5 s + 30 s): no. */
    feed(&s, motion(false, 7 * S), &t);
    feed(&s, motion(true, 10 * S), &t);
    feed(&s, dist(60, 1, 10 * S + 100 * MS), &t);
    CHECK(!feed(&s, dist(60, 1, 10 * S + 200 * MS), &t));
    CHECK(!feed(&s, dist(60, 1, 34 * S), &t));
    /* Cooldown over (>= 35 s), same episode, still in band: yes. */
    CHECK(feed(&s, dist(60, 1, 35 * S), &t) && t.t_motion_ns == 10 * S);

    /* Busy blocks a new episode too. */
    s = fresh();
    feed(&s, motion(true, 0), &t);
    feed(&s, dist(60, 1, 100 * MS), &t);
    CHECK(feed(&s, dist(60, 1, 200 * MS), &t));
    feed(&s, motion(false, 1 * S), &t);
    feed(&s, motion(true, 2 * S), &t);
    feed(&s, dist(60, 1, 2 * S + 100 * MS), &t);
    CHECK(!feed(&s, dist(60, 1, 2 * S + 200 * MS), &t));

    /* confirm = 1 and 0 (treated as 1). */
    inv_params p;
    inv_params_default(&p);
    p.confirm = 0;
    inv_policy_init(&s, &p);
    feed(&s, motion(true, 0), &t);
    CHECK(feed(&s, dist(60, 1, 100 * MS), &t) && t.readings == 1);
}

static void test_parse_result(void)
{
    inv_worker_result w;
    const char *log = "crop_investigate: recording 3 s into data/video\n"
                      "result.status=ok\n"
                      "result.verdict=bird\r\n"
                      "result.rule=sauvola_fg>=0.04@50%\n"
                      "result.n_frames=6\nresult.n_fg=4\n"
                      "result.mean_fg=0.061000\nresult.max_fg=0.090000\n"
                      "result.video=data/video/my clip,1.h264\n"
                      "result.frames_dir=data/frames/x\n"
                      "result.unknown=whatever\n"
                      "noise result.status=bad\n";
    CHECK(inv_parse_result(log, &w) == 9);
    CHECK(strcmp(w.status, "ok") == 0 && strcmp(w.verdict, "bird") == 0);
    CHECK(strcmp(w.rule, "sauvola_fg>=0.04@50%") == 0);
    CHECK(w.n_frames == 6 && w.n_fg == 4);
    CHECK_NEAR(w.mean_fg, 0.061, 1e-12);
    CHECK_NEAR(w.max_fg, 0.09, 1e-12);
    CHECK(strcmp(w.video, "data/video/my clip,1.h264") == 0);
    CHECK(strcmp(w.frames_dir, "data/frames/x") == 0);

    CHECK(inv_parse_result("", &w) == 0 && w.status[0] == '\0');
    CHECK(inv_parse_result("garbage\nresult.status\n", &w) == 0);
    CHECK(inv_parse_result("result.status=camera_error", &w) == 1); /* no final newline */
    CHECK(strcmp(w.status, "camera_error") == 0);
    /* Later lines win; long values are truncated, not overflowed. */
    char big[1200] = "result.verdict=";
    memset(big + 15, 'x', 1000);
    big[1015] = '\0';
    CHECK(inv_parse_result(big, &w) == 1 && strlen(w.verdict) == sizeof w.verdict - 1);
}

static void test_format_row(void)
{
    inv_row r = {
        .event_id = 12,
        .inv_id = "inv_20261207T040000_000",
        .trig = {.t_motion_ns = 1000, .t_trigger_ns = 2000, .distance_cm = 48.25, .readings = 2},
        .t_trigger_wall = {.tv_sec = 0, .tv_nsec = 0},
        .spawn_latency_ms = 1.5,
        .total_ms = 8123.4,
        .status = "ok",
        .worker_exit = 0,
        .log = "data/investigations/inv_20261207T040000_000.log",
    };
    strcpy(r.w.verdict, "bird");
    strcpy(r.w.rule, "sauvola_fg>=0.04@50%");
    r.w.n_frames = 6;
    r.w.n_fg = 4;
    r.w.mean_fg = 0.061;
    r.w.max_fg = 0.09;
    strcpy(r.w.video, "data/video/a,b.h264");
    strcpy(r.w.frames_dir, "data/frames/x");
    char buf[4096];
    CHECK(inv_format_row(buf, sizeof buf, &r) > 0);
    CHECK(strcmp(buf, "12,inv_20261207T040000_000,1000,2000,1970-01-01T00:00:00.000000Z,48.25,2,"
                      "1.5,8123.4,ok,0,bird,sauvola_fg>=0.04@50%,6,4,0.0610,0.0900,"
                      "\"data/video/a,b.h264\",data/frames/x,"
                      "data/investigations/inv_20261207T040000_000.log\n") == 0);

    /* A spawn error: no worker exit, no spawn latency, empty classifier fields;
     * still 19 columns. */
    inv_row e = {.inv_id = "inv_x", .status = "spawn_error", .worker_exit = -1,
                 .spawn_latency_ms = -1, .trig = {.distance_cm = 60, .readings = 2}};
    CHECK(inv_format_row(buf, sizeof buf, &e) > 0);
    int commas = 0;
    for (const char *p = buf; *p; p++)
        commas += *p == ',';
    CHECK(commas == 19);
    CHECK(strstr(buf, ",spawn_error,,,,,,,,,,\n") != NULL);
    int hc = 0;
    for (const char *p = INV_CSV_HEADER; *p; p++)
        hc += *p == ',';
    CHECK(hc == 19);
    CHECK(inv_format_row(buf, 10, &r) == -1);

    /* The prefix splitter reads back what inv_format_row wrote. */
    CHECK(inv_format_row(buf, sizeof buf, &r) > 0);
    char *f[INV_COL_VERDICT + 1];
    CHECK(inv_split_prefix(buf, f, INV_COL_VERDICT + 1) == INV_COL_VERDICT + 1);
    CHECK(strcmp(f[INV_COL_EVENT_ID], "12") == 0);
    CHECK(strcmp(f[INV_COL_STATUS], "ok") == 0);
    CHECK(strcmp(f[INV_COL_VERDICT], "bird") == 0);
    char hdr[] = INV_CSV_HEADER;
    CHECK(inv_split_prefix(hdr, f, INV_COL_VERDICT + 1) == INV_COL_VERDICT + 1);
    CHECK(strcmp(f[INV_COL_EVENT_ID], "event_id") == 0 && strcmp(f[INV_COL_STATUS], "status") == 0 &&
          strcmp(f[INV_COL_VERDICT], "verdict") == 0);
    char shortline[] = "1,a,b\n";
    CHECK(inv_split_prefix(shortline, f, 5) == 3 && strcmp(f[2], "b") == 0);
}

int main(void)
{
    test_needs_both_sensors();
    test_count_resets();
    test_busy_episode_cooldown();
    test_parse_result();
    test_format_row();
    TEST_DONE("test_investigate");
}
