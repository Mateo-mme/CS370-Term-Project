/* crop_feval: how well does each crop_features column separate hand-labelled
 * bird frames from empty ones? (Phase 8, slice 3)
 * One CSV row per feature on stdout, sorted by separation; summary on stderr.
 * Measurement only: no frame is classified. Exit status is an fe_status. */
#include "feval.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void usage(const char *prog)
{
    fprintf(stderr,
            "usage: %s --labels=LABELS.csv FEATURES.csv\n"
            "  FEATURES.csv  frame CSV from crop_features (not --regions)\n"
            "  LABELS.csv    lines \"path,label\"; label is bird, none or skip;\n"
            "                a path ending in '/' labels every frame in that run directory\n",
            prog);
}

typedef struct {
    size_t    col;
    size_t    n_missing;
    fe_result r;
    fe_status s;
} feature_eval;

static int cmp_eval(const void *a, const void *b)
{
    const feature_eval *x = a, *y = b;
    bool xa = x->s == FE_OK, ya = y->s == FE_OK;
    if (xa != ya)
        return ya - xa; /* evaluated features first */
    if (xa && x->r.auc != y->r.auc)
        return (x->r.auc < y->r.auc) - (x->r.auc > y->r.auc); /* best separation first */
    return (x->col > y->col) - (x->col < y->col);
}

static void num(double v)
{
    if (isnan(v))
        putchar(',');
    else
        printf(",%.6g", v);
}

int main(int argc, char **argv)
{
    const char *labels_path = NULL, *features_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "--labels=", 9) == 0 && argv[i][9])
            labels_path = argv[i] + 9;
        else if (argv[i][0] == '-' || features_path) {
            usage(argv[0]);
            return FE_ERR_ARGS;
        } else
            features_path = argv[i];
    }
    if (!labels_path || !features_path) {
        usage(argv[0]);
        return FE_ERR_ARGS;
    }

    char err[512] = "";
    fe_labels L;
    fe_table t;
    fe_status s = fe_labels_load(labels_path, &L, err, sizeof err);
    if (s != FE_OK) {
        fprintf(stderr, "crop_feval: %s\n", err);
        return s;
    }
    s = fe_table_load(features_path, &L, &t, err, sizeof err);
    if (s != FE_OK) {
        fprintf(stderr, "crop_feval: %s\n", err);
        fe_labels_free(&L);
        return s;
    }

    /* Summary: what was used. */
    size_t nb = 0, nn = 0;
    for (size_t i = 0; i < t.nrows; i++)
        t.label[i] == FE_BIRD ? nb++ : nn++;
    fprintf(stderr,
            "crop_feval: %zu frame(s) used: bird=%zu none=%zu; not used: skip=%zu "
            "unlabelled=%zu status-not-ok=%zu\n",
            t.nrows, nb, nn, t.n_skip, t.n_unlabelled, t.n_dropped);
    size_t bird_runs = 0, none_runs = 0;
    for (size_t r = 0; r < t.nruns; r++) {
        size_t b = 0, n = 0;
        for (size_t i = 0; i < t.nrows; i++)
            if (t.run[i] == r)
                t.label[i] == FE_BIRD ? b++ : n++;
        bird_runs += b > 0;
        none_runs += n > 0;
        fprintf(stderr, "crop_feval:   run %s: bird=%zu none=%zu\n", t.runs[r], b, n);
    }
    for (size_t i = 0; i < L.n; i++)
        if (!L.e[i].used)
            fprintf(stderr, "crop_feval: warning: %s:%u: %s matched no frame\n", labels_path,
                    L.e[i].line, L.e[i].path);
    if (bird_runs < 2 || none_runs < 2)
        fprintf(stderr,
                "crop_feval: note: leave-one-run-out needs >= 2 bird runs and >= 2 none runs "
                "(have %zu and %zu); folds lacking a class are skipped\n",
                bird_runs, none_runs);
    if (t.saw_knn)
        fprintf(stderr, "crop_feval: note: KNN features: frames used to build the background "
                        "model must not be labelled\n");
    if (nb == 0 || nn == 0) {
        fprintf(stderr, "crop_feval: %s\n", fe_status_str(FE_ERR_TOO_FEW));
        fe_table_free(&t);
        fe_labels_free(&L);
        return FE_ERR_TOO_FEW;
    }

    /* Evaluate every feature column. */
    feature_eval *ev = calloc(t.ncols, sizeof *ev);
    fe_sample *smp = malloc((t.nrows ? t.nrows : 1) * sizeof *smp);
    size_t nev = 0;
    s = (ev && smp) ? FE_OK : FE_ERR_NOMEM;
    for (size_t c = 0; s == FE_OK && c < t.ncols; c++) {
        if (!fe_is_feature_column(t.colnames[c]))
            continue;
        size_t m = 0, missing = 0;
        for (size_t i = 0; i < t.nrows; i++) {
            double v = t.vals[i * t.ncols + c];
            if (isnan(v)) {
                missing++;
                continue;
            }
            smp[m++] = (fe_sample){v, t.label[i], t.run[i]};
        }
        feature_eval *e = &ev[nev++];
        e->col = c;
        e->n_missing = missing;
        e->s = fe_evaluate(smp, m, &e->r);
        if (e->s == FE_ERR_NOMEM)
            s = FE_ERR_NOMEM;
    }
    if (s != FE_OK) {
        fprintf(stderr, "crop_feval: %s\n", fe_status_str(s));
    } else {
        qsort(ev, nev, sizeof *ev, cmp_eval);
        printf("feature,n_bird,n_none,n_missing,mean_bird,sd_bird,mean_none,sd_none,auc,dir,"
               "threshold,bacc_in,bacc_loro,folds_used,folds_skipped\n");
        for (size_t k = 0; k < nev; k++) {
            const feature_eval *e = &ev[k];
            const fe_result *r = &e->r;
            printf("%s,%zu,%zu,%zu", t.colnames[e->col], r->n_bird, r->n_none, e->n_missing);
            num(r->mean_bird);
            num(r->sd_bird);
            num(r->mean_none);
            num(r->sd_none);
            num(r->auc);
            printf(",%s", e->s == FE_OK ? (r->dir > 0 ? ">" : "<") : "");
            num(r->threshold);
            num(r->bacc_in);
            num(r->bacc_loro);
            printf(",%u,%u\n", r->folds_used, r->folds_skipped);
        }
    }
    free(smp);
    free(ev);
    fe_table_free(&t);
    fe_labels_free(&L);
    return s;
}
