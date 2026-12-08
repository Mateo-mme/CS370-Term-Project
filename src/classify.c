#include "classify.h"

#include <math.h>
#include <stdio.h>

const char *cls_verdict_str(cls_verdict v)
{
    switch (v) {
    case CLS_BIRD:    return "bird";
    case CLS_NO_BIRD: return "no_bird";
    case CLS_UNKNOWN: break;
    }
    return "unknown";
}

void cls_params_default(cls_params *p)
{
    *p = (cls_params){.fg_min = 0.04, .min_share = 0.5, .min_frames = 2};
}

int cls_rule_name(char *dst, size_t n, const cls_params *p)
{
    return snprintf(dst, n, "sauvola_fg>=%g@%g%%", p->fg_min, p->min_share * 100.0);
}

cls_verdict cls_sauvola_rule(const double *fg, size_t n, const cls_params *p, cls_result *out)
{
    *out = (cls_result){.verdict = CLS_UNKNOWN, .n = n};
    double sum = 0;
    for (size_t i = 0; i < n; i++) {
        sum += fg[i];
        if (fg[i] > out->max_fg)
            out->max_fg = fg[i];
        if (fg[i] >= p->fg_min)
            out->n_fg++;
    }
    out->mean_fg = n ? sum / (double)n : 0.0;
    if (n < p->min_frames || n == 0)
        return out->verdict;
    /* n_fg / n >= min_share, without dividing */
    out->verdict = (double)out->n_fg >= p->min_share * (double)n ? CLS_BIRD : CLS_NO_BIRD;
    return out->verdict;
}

/* ---------- multi-feature classifier: per-frame gates ---------- */

const char *cls_frame_why_str(cls_frame_why w)
{
    switch (w) {
    case CLS_F_PASS:      return "pass";
    case CLS_F_FG:        return "fg";
    case CLS_F_NO_REGION: return "no_region";
    case CLS_F_FILL:      return "fill";
    case CLS_F_ASPECT:    return "aspect";
    case CLS_F_SKIN:      return "skin";
    case CLS_F_SIZE:      return "size";
    case CLS_F_AREA:      return "area";
    case CLS_F_CONFIG:    return "config";
    }
    return "unknown";
}

void cls_multi_params_default(cls_multi_params *p)
{
    cls_params old;
    cls_params_default(&old);
    /* Only fg_min rejects anything by default (the old rule's value); every
     * other gate is open. See classify.h for the TODOs. */
    *p = (cls_multi_params){
        .fg_min = old.fg_min,
        .fill_min = 0.0, .fill_max = 1.0,
        .aspect_min = 0.0, .aspect_max = INFINITY,
        .skin_hue_lo = 0.0, .skin_hue_hi = 360.0, .skin_sat_lo = 0.0, .skin_sat_hi = 1.0,
        .skin_max = 1.0,
        .len_min_cm = 0.0, .len_max_cm = INFINITY,
        .focal_px = 0.0, .focal_ref_w = 0.0, .cam_offset_cm = 0.0,
        .area_frac_min = 0.0, .area_frac_max = 1.0,
        .min_frames = old.min_frames, .min_share = old.min_share,
        .k_consec = 1, .k_end = 1,
    };
}

static bool hue_in(double h, double lo, double hi)
{
    return lo <= hi ? (h >= lo && h < hi) : (h >= lo || h < hi);
}

void cls_frame_from_fx(const fx_features *f, const cls_multi_params *p, cls_frame *out)
{
    *out = (cls_frame){.fg_frac = f->fg_frac, .w = f->w, .h = f->h};
    if (f->n_kept == 0)
        return;
    const fx_region *r = &f->regions[0];
    out->has_region = true;
    out->area = r->area;
    out->w_px = r->x1 - r->x0 + 1;
    out->h_px = r->y1 - r->y0 + 1;
    out->fill = r->fill;
    out->aspect = r->aspect;
    uint64_t skin = 0;
    for (int hb = 0; hb < FX_HS_HUE_BINS; hb++) {
        if (!hue_in(hb * 10.0 + 5.0, p->skin_hue_lo, p->skin_hue_hi))
            continue;
        for (int sb = 0; sb < FX_HS_SAT_BINS; sb++) {
            double s = sb * 0.1 + 0.05;
            if (s >= p->skin_sat_lo && s <= p->skin_sat_hi)
                skin += f->r1_hs[hb][sb];
        }
    }
    out->skin_frac = r->area ? (double)skin / r->area : 0.0;
}

cls_frame_why cls_frame_check(const cls_frame *f, double distance_cm, const cls_multi_params *p,
                              double *len_cm)
{
    if (len_cm)
        *len_cm = NAN;
    bool have_d = isfinite(distance_cm) && distance_cm > 0.0;
    bool shape_set = p->fill_min > 0.0 || p->fill_max < 1.0 || p->aspect_min > 0.0 ||
                     p->aspect_max < INFINITY || p->skin_max < 1.0;
    bool size_set = p->len_min_cm > 0.0 || p->len_max_cm < INFINITY;
    bool area_set = p->area_frac_min > 0.0 || p->area_frac_max < 1.0;

    if (f->fg_frac < p->fg_min)
        return CLS_F_FG;
    if (!f->has_region)
        return shape_set || (have_d ? size_set : area_set) ? CLS_F_NO_REGION : CLS_F_PASS;
    if (f->fill < p->fill_min || f->fill > p->fill_max)
        return CLS_F_FILL;
    if (f->aspect < p->aspect_min || f->aspect > p->aspect_max)
        return CLS_F_ASPECT;
    if (f->skin_frac > p->skin_max)
        return CLS_F_SKIN;

    if (have_d) {
        double d = distance_cm + p->cam_offset_cm;
        double focal = p->focal_px;
        if (focal > 0.0 && p->focal_ref_w > 0.0)
            focal = focal * f->w / p->focal_ref_w;
        bool usable = focal > 0.0 && d > 0.0;
        double len = usable ? (f->w_px > f->h_px ? f->w_px : f->h_px) * d / focal : NAN;
        if (len_cm)
            *len_cm = len;
        if (!size_set)
            return CLS_F_PASS;
        if (!usable)
            return CLS_F_CONFIG;
        return len < p->len_min_cm || len > p->len_max_cm ? CLS_F_SIZE : CLS_F_PASS;
    }
    if (f->w == 0 || f->h == 0)
        return area_set ? CLS_F_CONFIG : CLS_F_PASS;
    double frac = (double)f->area / ((double)f->w * f->h);
    return frac < p->area_frac_min || frac > p->area_frac_max ? CLS_F_AREA : CLS_F_PASS;
}

/* ---------- multi-feature classifier: clip rule ---------- */

cls_verdict cls_multi_classify(const cls_frame *f, size_t n, double distance_cm,
                               const cls_multi_params *p, cls_multi_result *out)
{
    *out = (cls_multi_result){.verdict = CLS_UNKNOWN, .n = n, .first_pass = n};
    if (n == 0 || n > CLS_MAX_FRAMES)
        return out->verdict;
    out->used_distance = isfinite(distance_cm) && distance_cm > 0.0;
    size_t run = 0;
    for (size_t i = 0; i < n; i++) {
        cls_frame_why w = cls_frame_check(&f[i], distance_cm, p, &out->len_cm[i]);
        out->why[i] = w;
        if (f[i].fg_frac >= p->fg_min)
            out->n_fg++;
        if (w == CLS_F_CONFIG)
            out->config_error = true;
        if (w == CLS_F_PASS) {
            if (out->n_pass++ == 0)
                out->first_pass = i;
            if (++run > out->longest_run)
                out->longest_run = run;
        } else {
            run = 0;
        }
    }
    out->end_run = run;
    if (n < p->min_frames || out->config_error)
        return out->verdict;
    size_t k_consec = p->k_consec ? p->k_consec : 1;
    size_t k_end = p->k_end ? p->k_end : 1;
    /* n_pass / n >= min_share, without dividing (as cls_sauvola_rule) */
    bool share = (double)out->n_pass >= p->min_share * (double)n;
    bool runs = out->longest_run >= k_consec || out->end_run >= k_end;
    out->verdict = share && runs ? CLS_BIRD : CLS_NO_BIRD;
    return out->verdict;
}

int cls_multi_rule_name(char *dst, size_t n, const cls_multi_params *p, bool used_distance)
{
    (void)p;
    return snprintf(dst, n, "multi1:%s", used_distance ? "dist" : "img");
}
