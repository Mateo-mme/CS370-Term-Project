/* Bird / no-bird verdict for one investigation (integration slice 1).
 *
 * PROVISIONAL RULE, measured, not trained: a frame "has foreground" if its
 * Sauvola foreground fraction (imgfeat.c) is >= fg_min; the clip is "bird"
 * if at least min_share of its analysed frames do. The defaults come from
 * HW-FE-1 (tests/hw/RESULTS.md): crop_feval chose 0.03985 for Sauvola
 * fg_frac, leave-one-run-out balanced accuracy 1.0, on ONE scene with
 * PRINTED (proxy) birds. Any dark object close to the camera also passes.
 *
 * This is the single entry point to replace with a real classifier. */
#ifndef CLASSIFY_H
#define CLASSIFY_H

#include "imgfeat.h" /* fx_features (types only) */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum { CLS_UNKNOWN = 0, CLS_NO_BIRD, CLS_BIRD } cls_verdict;

const char *cls_verdict_str(cls_verdict v); /* "unknown", "no_bird", "bird" */

typedef struct {
    double fg_min;     /* per-frame Sauvola fg_frac threshold, default 0.04 */
    double min_share;  /* share of frames that must pass, default 0.5 */
    size_t min_frames; /* fewer analysed frames -> CLS_UNKNOWN, default 2 */
} cls_params;

void cls_params_default(cls_params *p);

/* Short description of the rule for the results file, e.g. "sauvola_fg>=0.04@50%".
 * Returns snprintf's result. */
int cls_rule_name(char *dst, size_t n, const cls_params *p);

typedef struct {
    cls_verdict verdict;
    size_t      n;       /* frames analysed */
    size_t      n_fg;    /* frames with fg >= fg_min */
    double      mean_fg; /* 0 if n == 0 */
    double      max_fg;
} cls_result;

/* fg[i] is the Sauvola foreground fraction of frame i (0..1). */
cls_verdict cls_sauvola_rule(const double *fg, size_t n, const cls_params *p, cls_result *out);

/* ---------- multi-feature classifier (not wired into the worker yet) ----------
 *
 * Per-frame gates on fg_frac, the largest region's (r1) fill, aspect and skin
 * fraction, and its size: the real length from the HC-SR04 distance when there
 * is one, otherwise the region's share of the frame (image-only fallback).
 * Every threshold lives in cls_multi_params. Apart from fg_min, the defaults
 * are open (the gate never rejects), so the defaults are no more permissive
 * than cls_sauvola_rule. No values are guessed: they are set from the HW-CLS
 * clips. Own C code only; no model. */

/* One analysed frame (from cls_frame_from_fx, or built by hand in tests). */
typedef struct {
    double   fg_frac;
    bool     has_region;   /* a largest region (r1) exists */
    uint32_t w, h;         /* frame size, px */
    uint32_t area;         /* r1 area, px */
    uint32_t w_px, h_px;   /* r1 bounding box, px */
    double   fill, aspect; /* r1 area / bbox area; bbox w / h */
    double   skin_frac;    /* share of r1 pixels inside the skin box */
} cls_frame;

/* Why a frame failed; the first failing gate wins, in this order. */
typedef enum {
    CLS_F_PASS = 0,
    CLS_F_FG,        /* fg_frac < fg_min */
    CLS_F_NO_REGION, /* a region gate is set but there is no r1 */
    CLS_F_FILL,
    CLS_F_ASPECT,
    CLS_F_SKIN,
    CLS_F_SIZE,      /* distance given: real length outside [len_min, len_max] */
    CLS_F_AREA,      /* no distance: area / frame outside [area_frac_min, max] */
    CLS_F_CONFIG     /* size gate set but focal_px <= 0 or distance + offset <= 0 */
} cls_frame_why;

const char *cls_frame_why_str(cls_frame_why w); /* "pass", "fg", ..., "config" */

typedef struct {
    /* Same value and source as cls_params.fg_min (HW-FE-1).
     * TODO: re-check against the HW-CLS clips recorded Wednesday. */
    double fg_min;
    /* TODO: set from the HW-CLS clips recorded Wednesday (open: 0 / 1). */
    double fill_min, fill_max;
    /* TODO: set from the HW-CLS clips recorded Wednesday (open: 0 / inf). */
    double aspect_min, aspect_max;
    /* Skin box on r1's hue x saturation histogram: a bin counts if its centre
     * is inside hue [lo, hi) degrees (wraps around when lo > hi) and
     * saturation [lo, hi]. TODO: set from the HW-CLS hand clips recorded
     * Wednesday (open: the full box, 0-360 deg, 0-1). */
    double skin_hue_lo, skin_hue_hi, skin_sat_lo, skin_sat_hi;
    /* Largest allowed skin_frac. TODO: set from the HW-CLS clips recorded
     * Wednesday (open: 1). */
    double skin_max;
    /* Real length of r1 when a distance is given:
     *   len_cm = max(w_px, h_px) * (distance_cm + cam_offset_cm) / f,
     *   f = focal_px * w / focal_ref_w   (f = focal_px if focal_ref_w is 0).
     * TODO: focal_px and cam_offset_cm from the calibration clip C0, and the
     * length range from the HW-CLS clips recorded Wednesday
     * (open: focal_px 0 = unknown, focal_ref_w 0, offset 0, 0 / inf). */
    double len_min_cm, len_max_cm;
    double focal_px, focal_ref_w, cam_offset_cm;
    /* Image-only fallback (no valid distance): r1 area / frame area.
     * TODO: set from the HW-CLS clips recorded Wednesday (open: 0 / 1). */
    double area_frac_min, area_frac_max;
    /* Clip rule: bird iff n_pass >= min_share * n AND (a run of >= k_consec
     * passing frames anywhere OR a run of >= k_end passing frames ending at
     * the last frame). k values below 1 count as 1. min_frames and min_share
     * are copied from cls_params_default (the HW-FE-1 rule), so with the
     * defaults the verdict equals cls_sauvola_rule's. TODO: set all four
     * from the HW-CLS clips recorded Wednesday (k_end < k_consec accepts a
     * subject that arrives late). */
    size_t min_frames; /* fewer analysed frames -> unknown (default 2) */
    double min_share;  /* default 0.5 */
    size_t k_consec;   /* default 1 */
    size_t k_end;      /* default 1 */
} cls_multi_params;

void cls_multi_params_default(cls_multi_params *p);

/* Fills out from crop_features' measurements (r1 = f->regions[0]); the skin
 * box comes from p. Without a region: has_region false, r1 fields 0. */
void cls_frame_from_fx(const fx_features *f, const cls_multi_params *p, cls_frame *out);

/* Applies the per-frame gates. distance_cm is valid if finite and > 0;
 * otherwise the image-only area gate is used instead of the size gate.
 * *len_cm (may be NULL) receives the real length when it can be computed
 * (valid distance, a region, focal_px > 0), else NaN. */
cls_frame_why cls_frame_check(const cls_frame *f, double distance_cm, const cls_multi_params *p,
                              double *len_cm);

#define CLS_MAX_FRAMES 64 /* same as the worker's MAX_FRAMES */

typedef struct {
    cls_verdict   verdict;
    size_t        n;             /* frames given */
    size_t        n_pass;        /* frames with why == CLS_F_PASS */
    size_t        n_fg;          /* frames with fg_frac >= fg_min (the CSV's n_fg_frames) */
    size_t        first_pass;    /* index of the first passing frame, or n if none */
    size_t        longest_run;   /* longest run of consecutive passing frames */
    size_t        end_run;       /* passing run ending at the last frame (0 if it fails) */
    bool          used_distance; /* distance valid: size gate instead of area gate */
    bool          config_error;  /* some frame returned CLS_F_CONFIG */
    cls_frame_why why[CLS_MAX_FRAMES];
    double        len_cm[CLS_MAX_FRAMES]; /* NaN where not computed */
} cls_multi_result;

/* Classifies one clip: f[0..n-1] in time order, one trigger distance for the
 * whole clip (invalid = image-only). Unknown if n == 0, n < min_frames,
 * n > CLS_MAX_FRAMES (nothing else is filled then), or any frame has a
 * configuration error. f may be NULL when n == 0. */
cls_verdict cls_multi_classify(const cls_frame *f, size_t n, double distance_cm,
                               const cls_multi_params *p, cls_multi_result *out);

/* "multi1:dist" or "multi1:img" for the results file. Returns snprintf's result. */
int cls_multi_rule_name(char *dst, size_t n, const cls_multi_params *p, bool used_distance);

#endif
