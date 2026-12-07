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

#include <stddef.h>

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

#endif
