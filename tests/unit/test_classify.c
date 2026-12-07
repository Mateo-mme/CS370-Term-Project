/* Software-only: the provisional Sauvola foreground rule (classify.c). */
#include "../test_util.h"
#include "classify.h"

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

int main(void)
{
    test_rule();
    test_names();
    TEST_DONE("test_classify");
}
