/* Software-only: the provisional Sauvola foreground rule (classify.c). */
#include "../test_util.h"
#include "classify.h"

#include <math.h>
#include <string.h>

static void test_rule(void)
{
    cls_params p;
    cls_params_default(&p);
    CHECK(p.fg_min == 0.04 && p.min_share == 0.5 && p.min_frames == 2);
    cls_result r;

    /* 3 of 6 frames pass: exactly half -> bird (boundary). */
    double half[] = {0.05, 0.10, 0.04, 0.01, 0.0, 0.039};
    CHECK(cls_sauvola_rule(half, 6, &p, &r) == CLS_BIRD);
    CHECK(r.verdict == CLS_BIRD && r.n == 6 && r.n_fg == 3);
    CHECK_NEAR(r.mean_fg, (0.05 + 0.10 + 0.04 + 0.01 + 0.0 + 0.039) / 6, 1e-12);
    CHECK(r.max_fg == 0.10);

    /* 2 of 6 -> no_bird. 0.04 itself passes (>=), 0.039 does not. */
    double two[] = {0.04, 0.2, 0.039, 0.0, 0.0, 0.0};
    CHECK(cls_sauvola_rule(two, 6, &p, &r) == CLS_NO_BIRD && r.n_fg == 2);

    /* Too few frames -> unknown, stats still filled. */
    double one[] = {0.9};
    CHECK(cls_sauvola_rule(one, 1, &p, &r) == CLS_UNKNOWN && r.n == 1 && r.n_fg == 1);
    CHECK(cls_sauvola_rule(NULL, 0, &p, &r) == CLS_UNKNOWN && r.n == 0 && r.mean_fg == 0);

    /* HW-FE-1 per-class means (Sauvola fg_frac): bird 0.074, empty 0.0077. */
    double bird[] = {0.074, 0.074, 0.074, 0.074, 0.074, 0.074};
    double empty[] = {0.0077, 0.0077, 0.0077, 0.0077, 0.0077, 0.0077};
    CHECK(cls_sauvola_rule(bird, 6, &p, &r) == CLS_BIRD);
    CHECK(cls_sauvola_rule(empty, 6, &p, &r) == CLS_NO_BIRD && r.n_fg == 0);

    /* Other parameters. */
    p.min_share = 0.75;
    CHECK(cls_sauvola_rule(half, 6, &p, &r) == CLS_NO_BIRD);
}

static void test_names(void)
{
    cls_params p;
    cls_params_default(&p);
    char buf[64];
    cls_rule_name(buf, sizeof buf, &p);
    CHECK(strcmp(buf, "sauvola_fg>=0.04@50%") == 0);
    CHECK(strcmp(cls_verdict_str(CLS_BIRD), "bird") == 0);
    CHECK(strcmp(cls_verdict_str(CLS_NO_BIRD), "no_bird") == 0);
    CHECK(strcmp(cls_verdict_str(CLS_UNKNOWN), "unknown") == 0);
}

/* ---------- multi-feature classifier: per-frame gates (step 2) ----------
 * All inputs below are SYNTHETIC feature structs, not camera data. Gate
 * values set in these tests are illustrative test values, not calibrated
 * ones (calibration comes from the HW-CLS clips). */

/* A frame that passes with every gate open: fg above 0.04, a 100x50 region
 * (area 4000 of 640x480, fill 0.8, aspect 2.0), no skin. */
static cls_frame frame_ok(void)
{
    return (cls_frame){.fg_frac = 0.05, .has_region = true, .w = 640, .h = 480,
                       .area = 4000, .w_px = 100, .h_px = 50, .fill = 0.8,
                       .aspect = 2.0, .skin_frac = 0.0};
}

static void test_multi_defaults(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    cls_params old;
    cls_params_default(&old);
    CHECK(m.fg_min == old.fg_min); /* same fg threshold as the old rule */

    double len;
    cls_frame f = frame_ok();
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_PASS);
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_PASS);
    f.fg_frac = 0.04; /* boundary: >= passes, as in cls_sauvola_rule */
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_PASS);
    f.fg_frac = 0.039;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_FG);

    /* With every region gate open, a frame without a region still passes on
     * fg alone, exactly like the old rule. */
    cls_frame none = {.fg_frac = 0.05, .w = 640, .h = 480};
    CHECK(cls_frame_check(&none, 20.0, &m, &len) == CLS_F_PASS);
    CHECK(cls_frame_check(&none, -1.0, &m, &len) == CLS_F_PASS);

    CHECK(strcmp(cls_frame_why_str(CLS_F_PASS), "pass") == 0);
    CHECK(strcmp(cls_frame_why_str(CLS_F_SKIN), "skin") == 0);
    CHECK(strcmp(cls_frame_why_str(CLS_F_CONFIG), "config") == 0);
}

/* Each gate on its own: inside its range passes, outside gives its reason. */
static void test_multi_each_gate(void)
{
    cls_multi_params m;
    double len;
    cls_frame f = frame_ok();

    cls_multi_params_default(&m);
    m.fill_min = 0.5;
    m.fill_max = 0.9;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_PASS);
    f.fill = 0.4;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_FILL);
    f.fill = 0.95;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_FILL);

    f = frame_ok();
    cls_multi_params_default(&m);
    m.aspect_min = 1.0;
    m.aspect_max = 3.0;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_PASS);
    f.aspect = 0.5;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_ASPECT);
    f.aspect = 3.5;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_ASPECT);

    f = frame_ok();
    cls_multi_params_default(&m);
    m.skin_max = 0.3;
    f.skin_frac = 0.3; /* boundary: <= passes */
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_PASS);
    f.skin_frac = 0.31;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_SKIN);

    /* Image-only fallback: area_frac = 4000 / 307200 = 0.0130. */
    f = frame_ok();
    cls_multi_params_default(&m);
    m.area_frac_min = 0.01;
    m.area_frac_max = 0.02;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_PASS);
    m.area_frac_min = 0.02;
    m.area_frac_max = 0.5;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_AREA);
    m.area_frac_min = 0.0;
    m.area_frac_max = 0.01;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_AREA);

    /* Size with a distance: 100 px wide, 20 cm, f = 640 px -> 3.125 cm. */
    f = frame_ok();
    cls_multi_params_default(&m);
    m.focal_px = 640.0;
    m.len_min_cm = 3.0;
    m.len_max_cm = 4.0;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_PASS);
    CHECK_NEAR(len, 3.125, 1e-12);
    m.len_min_cm = 3.2;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_SIZE);
    m.len_min_cm = 0.0;
    m.len_max_cm = 3.0;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_SIZE);
}

static void test_multi_no_region(void)
{
    cls_multi_params m;
    double len;
    cls_frame none = {.fg_frac = 0.05, .w = 640, .h = 480};

    /* Any region gate that is set needs a region. */
    cls_multi_params_default(&m);
    m.fill_min = 0.1;
    CHECK(cls_frame_check(&none, -1.0, &m, &len) == CLS_F_NO_REGION);
    cls_multi_params_default(&m);
    m.aspect_max = 5.0;
    CHECK(cls_frame_check(&none, -1.0, &m, &len) == CLS_F_NO_REGION);
    cls_multi_params_default(&m);
    m.skin_max = 0.5;
    CHECK(cls_frame_check(&none, -1.0, &m, &len) == CLS_F_NO_REGION);
    cls_multi_params_default(&m);
    m.area_frac_min = 0.001;
    CHECK(cls_frame_check(&none, -1.0, &m, &len) == CLS_F_NO_REGION);
    cls_multi_params_default(&m);
    m.focal_px = 640.0;
    m.len_max_cm = 30.0;
    CHECK(cls_frame_check(&none, 20.0, &m, &len) == CLS_F_NO_REGION);

    /* fg is checked first. */
    none.fg_frac = 0.01;
    CHECK(cls_frame_check(&none, -1.0, &m, &len) == CLS_F_FG);
}

/* Size arithmetic: len_cm = max(w_px, h_px) * (d + offset) / f, where
 * f = focal_px * w / focal_ref_w (or focal_px when focal_ref_w is 0). */
static void test_multi_size_arithmetic(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    m.focal_px = 640.0;
    double len;

    cls_frame f = frame_ok();
    f.w_px = 320;
    f.h_px = 100;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_PASS);
    CHECK_NEAR(len, 10.0, 1e-12);

    f.w_px = 100; /* the taller side counts */
    f.h_px = 320;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_PASS);
    CHECK_NEAR(len, 10.0, 1e-12);

    /* focal_px measured on 640-px frames, applied to a 1280-px frame:
     * f = 1280 px, so 320 px at 20 cm -> 5.0 cm. */
    f = frame_ok();
    f.w = 1280;
    f.h = 960;
    f.w_px = 320;
    m.focal_ref_w = 640.0;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_PASS);
    CHECK_NEAR(len, 5.0, 1e-12);

    /* Offset between the HC-SR04's and the camera's reference points. */
    f = frame_ok();
    f.w_px = 320;
    m.focal_ref_w = 0.0;
    m.cam_offset_cm = 3.0;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_PASS);
    CHECK_NEAR(len, 11.5, 1e-12);

    /* No focal length: length is not computed (NaN), and with the size gate
     * open that is not an error. */
    cls_multi_params_default(&m);
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_PASS);
    CHECK(isnan(len));
}

/* No valid distance (negative, zero, NaN, infinite): the area gate decides,
 * the size gate is not applied and len_cm is NaN. */
static void test_multi_image_fallback(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    m.focal_px = 640.0;
    m.len_max_cm = 1.0;    /* frame_ok at 20 cm is 3.125 cm: fails size */
    m.area_frac_max = 0.5; /* frame_ok's 0.013 passes area */
    cls_frame f = frame_ok();
    double len;

    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_SIZE);
    const double bad[] = {-1.0, 0.0, NAN, INFINITY, -INFINITY};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        len = 0.0;
        CHECK(cls_frame_check(&f, bad[i], &m, &len) == CLS_F_PASS);
        CHECK(isnan(len));
    }
    m.area_frac_max = 0.01;
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_AREA);
    /* With a valid distance the area gate is not applied. */
    m.len_max_cm = 100.0;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_PASS);
}

/* Size gate set but its inputs are unusable: a configuration error, not a guess. */
static void test_multi_config(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    m.len_min_cm = 5.0; /* size gate set, focal_px still 0 */
    cls_frame f = frame_ok();
    double len;
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_CONFIG);
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_PASS); /* not used without distance */

    m.focal_px = 640.0;
    m.cam_offset_cm = -25.0; /* 20 + (-25) <= 0 */
    CHECK(cls_frame_check(&f, 20.0, &m, &len) == CLS_F_CONFIG);
}

/* Synthetic fx_features with one region whose histogram is filled by hand. */
static fx_features fx_one_region(void)
{
    fx_features x;
    memset(&x, 0, sizeof x);
    x.w = 640;
    x.h = 480;
    x.fg_frac = 0.07;
    x.n_regions = x.n_kept = 1;
    x.regions[0] = (fx_region){.area = 200, .x0 = 30, .y0 = 20, .x1 = 49, .y1 = 29,
                               .fill = 1.0, .aspect = 2.0};
    return x;
}

static void test_multi_from_fx(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    cls_frame f;

    fx_features x = fx_one_region();
    x.r1_hs[3][9] = 150; /* hue 30-40, sat 0.9-1.0 */
    x.r1_grey = 50;
    cls_frame_from_fx(&x, &m, &f);
    CHECK(f.has_region && f.w == 640 && f.h == 480 && f.area == 200);
    CHECK(f.w_px == 20 && f.h_px == 10);
    CHECK(f.fill == 1.0 && f.aspect == 2.0 && f.fg_frac == 0.07);
    CHECK_NEAR(f.skin_frac, 150.0 / 200.0, 1e-12); /* full box: all but grey */

    /* Plain box: a bin counts if its centre is inside. Bin 2 has centre 25 deg. */
    x = fx_one_region();
    x.r1_hs[2][4] = 100;
    x.r1_hs[3][4] = 100;
    m.skin_hue_lo = 20.0;
    m.skin_hue_hi = 40.0;
    m.skin_sat_lo = 0.4;
    m.skin_sat_hi = 0.5;
    cls_frame_from_fx(&x, &m, &f);
    CHECK_NEAR(f.skin_frac, 1.0, 1e-12);
    m.skin_hue_lo = 26.0; /* excludes bin 2 (centre 25) */
    cls_frame_from_fx(&x, &m, &f);
    CHECK_NEAR(f.skin_frac, 0.5, 1e-12);
    m.skin_hue_lo = 20.0;
    m.skin_sat_lo = 0.46; /* excludes sat bin 4 (centre 0.45) */
    cls_frame_from_fx(&x, &m, &f);
    CHECK_NEAR(f.skin_frac, 0.0, 1e-12);

    /* Wrap-around hue box 340 -> 40: bins 34, 35, 0, 1, 2, 3; not 4 or 33. */
    x = fx_one_region();
    x.r1_hs[34][5] = 20;
    x.r1_hs[35][5] = 20;
    x.r1_hs[0][5] = 20;
    x.r1_hs[3][5] = 20;
    x.r1_hs[4][5] = 60;
    x.r1_hs[33][5] = 60;
    cls_multi_params_default(&m);
    m.skin_hue_lo = 340.0;
    m.skin_hue_hi = 40.0;
    cls_frame_from_fx(&x, &m, &f);
    CHECK_NEAR(f.skin_frac, 80.0 / 200.0, 1e-12);

    /* No region. */
    memset(&x, 0, sizeof x);
    x.w = 640;
    x.h = 480;
    x.fg_frac = 0.01;
    cls_frame_from_fx(&x, &m, &f);
    CHECK(!f.has_region && f.area == 0 && f.w_px == 0 && f.skin_frac == 0.0);
    CHECK(f.fg_frac == 0.01 && f.w == 640);
}

/* Why the skin gate exists: a saturated red bird (cardinal-like) must pass a
 * box of muted skin tones, and a muted orange (skin-like) region must fail.
 * SYNTHETIC histograms filled by hand. Red: by the HSV definition, pure red
 * has hue 0 and saturation 1.0 -> bin [0][9]. Muted orange: (200,150,110),
 * which test_imgfeat measures in bin [2][4]. The box and skin_max are
 * illustrative test values, not calibrated ones. */
static void test_multi_skin_reason(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    m.skin_hue_lo = 0.0;
    m.skin_hue_hi = 50.0;
    m.skin_sat_lo = 0.2;
    m.skin_sat_hi = 0.6;
    m.skin_max = 0.5;
    cls_frame f;
    double len;

    fx_features red = fx_one_region(); /* hue 0-10, sat 0.9-1.0 */
    red.r1_hs[0][9] = 200;
    cls_frame_from_fx(&red, &m, &f);
    CHECK_NEAR(f.skin_frac, 0.0, 1e-12);
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_PASS);

    fx_features skin = fx_one_region(); /* (200,150,110): hue 26.7, sat 0.45 */
    skin.r1_hs[2][4] = 200;
    cls_frame_from_fx(&skin, &m, &f);
    CHECK_NEAR(f.skin_frac, 1.0, 1e-12);
    CHECK(cls_frame_check(&f, -1.0, &m, &len) == CLS_F_SKIN);
}

/* ---------- multi-feature classifier: clip rule (step 3) ---------- */

/* Frames carrying only fg_frac (no region): with the region gates open this is
 * exactly what the old rule sees. */
static void frames_from_fg(const double *fg, size_t n, cls_frame *out)
{
    for (size_t i = 0; i < n; i++)
        out[i] = (cls_frame){.fg_frac = fg[i], .w = 640, .h = 480};
}

/* Runs both rules with defaults (and the same min_share) and checks the
 * verdicts are identical. Returns the verdict. */
static cls_verdict same_as_old(const double *fg, size_t n, double min_share)
{
    cls_params op;
    cls_params_default(&op);
    op.min_share = min_share;
    cls_result orr;
    cls_verdict old = cls_sauvola_rule(fg, n, &op, &orr);

    cls_multi_params m;
    cls_multi_params_default(&m);
    m.min_share = min_share;
    cls_frame f[CLS_MAX_FRAMES];
    frames_from_fg(fg, n, f);
    cls_multi_result r;
    cls_verdict v = cls_multi_classify(n ? f : NULL, n, -1.0, &m, &r);
    CHECK(v == old);
    CHECK(r.n_fg == orr.n_fg);
    return v;
}

/* The defaults are never more permissive than cls_sauvola_rule: on every fg
 * vector of test_rule (synthetic, plus HW-FE-1's per-class means) and on the
 * HW-INV-3 D values below, the verdicts are identical. */
static void test_multi_never_more_permissive(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    cls_params op;
    cls_params_default(&op);
    CHECK(m.min_frames == op.min_frames && m.min_share == op.min_share);
    CHECK(m.k_consec == 1 && m.k_end == 1);

    double half[] = {0.05, 0.10, 0.04, 0.01, 0.0, 0.039};
    double two[] = {0.04, 0.2, 0.039, 0.0, 0.0, 0.0};
    double one[] = {0.9};
    double bird[] = {0.074, 0.074, 0.074, 0.074, 0.074, 0.074};
    double empty[] = {0.0077, 0.0077, 0.0077, 0.0077, 0.0077, 0.0077};
    CHECK(same_as_old(half, 6, 0.5) == CLS_BIRD);
    CHECK(same_as_old(two, 6, 0.5) == CLS_NO_BIRD);
    CHECK(same_as_old(one, 1, 0.5) == CLS_UNKNOWN);
    CHECK(same_as_old(NULL, 0, 0.5) == CLS_UNKNOWN);
    CHECK(same_as_old(bird, 6, 0.5) == CLS_BIRD);
    CHECK(same_as_old(empty, 6, 0.5) == CLS_NO_BIRD);
    CHECK(same_as_old(half, 6, 0.75) == CLS_NO_BIRD);

    /* Setting a frame gate only removes passes: bird can become no_bird,
     * never the reverse. SYNTHETIC: half's frames, two of the three passing
     * ones given a region whose fill fails the gate. */
    cls_frame f[6];
    frames_from_fg(half, 6, f);
    for (size_t i = 0; i < 6; i++) {
        f[i].has_region = true;
        f[i].area = 100;
        f[i].w_px = f[i].h_px = 10;
        f[i].fill = 0.9;
        f[i].aspect = 1.0;
    }
    f[0].fill = f[1].fill = 0.1;
    m.fill_min = 0.5;
    cls_multi_result r;
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_NO_BIRD);
    CHECK(r.n_pass == 1 && r.n_fg == 3);
    CHECK(r.why[0] == CLS_F_FILL && r.why[2] == CLS_F_PASS && r.why[3] == CLS_F_FG);
}

/* Real per-frame Sauvola fg_frac values from tests/hw/RESULTS.md. */
static void test_multi_hw_inv3_d(void)
{
    cls_multi_params m;
    cls_frame f[6];
    cls_multi_result r;

    /* HW-INV-3 D rerun (hand in the camera's view, frames 2-5): recorded
     * verdict no_bird (2/6 >= 0.04). */
    double d_rerun[] = {0.0079, 0.0139, 0.0594, 0.0519, 0.0186, 0.0086};
    CHECK(same_as_old(d_rerun, 6, 0.5) == CLS_NO_BIRD);
    frames_from_fg(d_rerun, 6, f);
    cls_multi_params_default(&m);
    cls_multi_classify(f, 6, -1.0, &m, &r);
    CHECK(r.n_pass == 2 && r.first_pass == 2 && r.longest_run == 2 && r.end_run == 0);
    /* Lenient on late arrivals: frames 3-4 form a run of 2, so k_consec 2
     * calls this hand a bird; k_consec 3 does not. The leniency has to be
     * paid for with the shape/skin gates. */
    m.min_share = 0.0;
    m.k_consec = 2;
    m.k_end = 6;
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_BIRD);
    m.k_consec = 3;
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_NO_BIRD);

    /* HW-INV-3 D 4th run (hand only, 16-17 cm): recorded verdict bird, a
     * false positive. fg and the clip rule cannot reject it: 5 consecutive
     * passing frames that also reach the end of the clip. */
    double d_4th[] = {0.0278, 0.0548, 0.0819, 0.0822, 0.0812, 0.0805};
    CHECK(same_as_old(d_4th, 6, 0.5) == CLS_BIRD);
    frames_from_fg(d_4th, 6, f);
    cls_multi_params_default(&m);
    cls_multi_classify(f, 6, -1.0, &m, &r);
    CHECK(r.n_pass == 5 && r.first_pass == 1 && r.longest_run == 5 && r.end_run == 5);
    m.k_consec = 5;
    m.k_end = 5;
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_BIRD);
}

/* SYNTHETIC pass/fail patterns (fg 0.10 passes, 0.0 fails) with illustrative
 * params min_share 0, k_consec 3, k_end 2. */
static void test_multi_clip_patterns(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    m.min_share = 0.0;
    m.k_consec = 3;
    m.k_end = 2;
    cls_frame f[6];
    cls_multi_result r;

    /* A single noisy pass in the last frame is not a bird. */
    double noisy_last[] = {0, 0, 0, 0, 0, 0.10};
    frames_from_fg(noisy_last, 6, f);
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_NO_BIRD);
    CHECK(r.n_pass == 1 && r.end_run == 1 && r.longest_run == 1 && r.first_pass == 5);

    /* A late arrival of k_end frames is a bird. This is the HW-INV-3 C run 1
     * situation (the print arrived at the end of the clip); only "2/6" was
     * recorded there, no per-frame values, so this pattern is synthetic. */
    double late[] = {0, 0, 0, 0, 0.10, 0.10};
    frames_from_fg(late, 6, f);
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_BIRD);
    CHECK(r.end_run == 2 && r.longest_run == 2 && r.first_pass == 4);

    /* A single flicker mid-clip is not a bird. */
    double flicker[] = {0, 0, 0.10, 0, 0, 0};
    frames_from_fg(flicker, 6, f);
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_NO_BIRD);
    CHECK(r.end_run == 0 && r.longest_run == 1);

    /* A mid-clip run of k_consec frames is a bird. */
    double run3[] = {0, 0.10, 0.10, 0.10, 0, 0};
    frames_from_fg(run3, 6, f);
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_BIRD);
    CHECK(r.longest_run == 3 && r.end_run == 0 && r.n_pass == 3);

    /* No pass at all: first_pass == n. */
    double none[] = {0, 0, 0, 0, 0, 0};
    frames_from_fg(none, 6, f);
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_NO_BIRD);
    CHECK(r.first_pass == 6 && r.n_pass == 0);

    /* k values below 1 are treated as 1. */
    m.k_consec = 0;
    m.k_end = 0;
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_NO_BIRD);
    frames_from_fg(flicker, 6, f);
    CHECK(cls_multi_classify(f, 6, -1.0, &m, &r) == CLS_BIRD);
}

static void test_multi_unknown(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    cls_multi_result r;
    static cls_frame f[CLS_MAX_FRAMES + 1];
    for (size_t i = 0; i < CLS_MAX_FRAMES + 1; i++)
        f[i] = (cls_frame){.fg_frac = 0.10, .w = 640, .h = 480};

    CHECK(cls_multi_classify(NULL, 0, -1.0, &m, &r) == CLS_UNKNOWN && r.n == 0);
    CHECK(cls_multi_classify(f, 1, -1.0, &m, &r) == CLS_UNKNOWN && r.n == 1 && r.n_pass == 1);
    CHECK(cls_multi_classify(f, CLS_MAX_FRAMES, -1.0, &m, &r) == CLS_BIRD);
    CHECK(cls_multi_classify(f, CLS_MAX_FRAMES + 1, -1.0, &m, &r) == CLS_UNKNOWN);

    /* SYNTHETIC: size gate set, valid distance, no focal length: a
     * configuration error makes the clip unknown; the counts are still filled. */
    cls_frame g[3];
    for (size_t i = 0; i < 3; i++)
        g[i] = frame_ok();
    m.len_max_cm = 30.0;
    CHECK(cls_multi_classify(g, 3, 20.0, &m, &r) == CLS_UNKNOWN);
    CHECK(r.config_error && r.why[0] == CLS_F_CONFIG && r.n == 3 && r.n_fg == 3);
    /* Without a distance the size gate is not used: no error. */
    CHECK(cls_multi_classify(g, 3, -1.0, &m, &r) == CLS_BIRD && !r.config_error);
}

static void test_multi_distance_and_name(void)
{
    cls_multi_params m;
    cls_multi_params_default(&m);
    m.focal_px = 640.0;
    cls_frame g[2] = {frame_ok(), frame_ok()}; /* SYNTHETIC: 100 px wide */
    cls_multi_result r;

    CHECK(cls_multi_classify(g, 2, 20.0, &m, &r) == CLS_BIRD);
    CHECK(r.used_distance);
    CHECK_NEAR(r.len_cm[0], 3.125, 1e-12);
    CHECK_NEAR(r.len_cm[1], 3.125, 1e-12);

    CHECK(cls_multi_classify(g, 2, NAN, &m, &r) == CLS_BIRD);
    CHECK(!r.used_distance && isnan(r.len_cm[0]) && isnan(r.len_cm[1]));

    char buf[48];
    cls_multi_rule_name(buf, sizeof buf, &m, true);
    CHECK(strcmp(buf, "multi1:dist") == 0);
    cls_multi_rule_name(buf, sizeof buf, &m, false);
    CHECK(strcmp(buf, "multi1:img") == 0);
}

int main(void)
{
    test_rule();
    test_names();
    test_multi_defaults();
    test_multi_each_gate();
    test_multi_no_region();
    test_multi_size_arithmetic();
    test_multi_image_fallback();
    test_multi_config();
    test_multi_from_fx();
    test_multi_skin_reason();
    test_multi_never_more_permissive();
    test_multi_hw_inv3_d();
    test_multi_clip_patterns();
    test_multi_unknown();
    test_multi_distance_and_name();
    TEST_DONE("test_classify");
}
