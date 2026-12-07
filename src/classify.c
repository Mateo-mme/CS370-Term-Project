#include "classify.h"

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
