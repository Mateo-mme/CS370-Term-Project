/* Software-only: feature evaluation on synthetic labels, CSVs and samples
 * whose answers are known exactly. Files are written under mkdtemp().
 * _GNU_SOURCE is only for mallinfo2() (leak check, including error paths). */
#define _GNU_SOURCE
#include "../test_util.h"
#include "feval.h"

#include <dirent.h>
#include <malloc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char tmpdir[64];

static const char *write_file(const char *name, const char *text)
{
    static char path[8][160];
    static int slot;
    char *p = path[slot++ % 8];
    snprintf(p, 160, "%s/%s", tmpdir, name);
    FILE *f = fopen(p, "w");
    CHECK(f != NULL);
    if (f) {
        fputs(text, f);
        fclose(f);
    }
    return p;
}

/* ---------- CSV splitter ---------- */

static void test_split(void)
{
    char *f[8];
    char a[] = "x,\"a,b\",\"say \"\"hi\"\"\",,end";
    CHECK(fe_split_csv(a, f, 8) == 5);
    CHECK(strcmp(f[0], "x") == 0 && strcmp(f[1], "a,b") == 0 && strcmp(f[2], "say \"hi\"") == 0);
    CHECK(strcmp(f[3], "") == 0 && strcmp(f[4], "end") == 0);

    char b[] = "";
    CHECK(fe_split_csv(b, f, 8) == 1 && strcmp(f[0], "") == 0);
    char c[] = "a,b,";
    CHECK(fe_split_csv(c, f, 8) == 3 && strcmp(f[2], "") == 0);
    char d[] = "\"unterminated,x";
    CHECK(fe_split_csv(d, f, 8) == -1);
    char e[] = "\"q\"tail,x";
    CHECK(fe_split_csv(e, f, 8) == -1);
    char g[] = "a\"b,x";
    CHECK(fe_split_csv(g, f, 8) == -1);
    char h[] = "1,2,3,4";
    CHECK(fe_split_csv(h, f, 3) == -1);
    char i[] = "\"\"";
    CHECK(fe_split_csv(i, f, 8) == 1 && strcmp(f[0], "") == 0);
}

/* ---------- labels ---------- */

static void test_labels(void)
{
    char err[256];
    fe_labels L;
    const char *p = write_file("labels.csv", "# comment\n"
                                             "path,label\n"
                                             "\n"
                                             "runs/a/,bird\n"
                                             "runs/b/,none\n"
                                             "runs/a/frame_000003.ppm,skip\n"
                                             "runs/a/frame_000004.ppm,none\r\n"
                                             "runs/c/,bird\n");
    CHECK(fe_labels_load(p, &L, err, sizeof err) == FE_OK);
    CHECK(L.n == 5);
    CHECK(fe_labels_lookup(&L, "runs/a/frame_000001.ppm") == FE_BIRD);
    CHECK(fe_labels_lookup(&L, "runs/a/frame_000003.ppm") == FE_SKIP);
    CHECK(fe_labels_lookup(&L, "runs/a/frame_000004.ppm") == FE_NONE);
    CHECK(fe_labels_lookup(&L, "runs/b/frame_000001.ppm") == FE_NONE);
    CHECK(fe_labels_lookup(&L, "runs/x/frame_000001.ppm") == FE_UNLABELLED);
    CHECK(fe_labels_lookup(&L, "runs/a/sub/frame_000001.ppm") == FE_UNLABELLED); /* not direct */
    CHECK(fe_labels_lookup(&L, "frame_000001.ppm") == FE_UNLABELLED);
    CHECK(L.e[0].used && L.e[1].used && L.e[2].used && L.e[3].used && !L.e[4].used);
    fe_labels_free(&L);
    CHECK(L.e == NULL && L.n == 0);

    struct { const char *text, *want; fe_status s; } bad[] = {
        {"a/,maybe\n", "label must be bird, none or skip", FE_ERR_PARSE},
        {"a/,bird\nb/,none\na/,none\n", "duplicate path (first on line 1)", FE_ERR_PARSE},
        {"a/\n", "expected \"path,label\"", FE_ERR_PARSE},
        {"a/,bird,extra\n", "expected \"path,label\"", FE_ERR_PARSE},
        {",bird\n", "empty path", FE_ERR_PARSE},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        p = write_file("bad_labels.csv", bad[i].text);
        err[0] = '\0';
        L.n = 99;
        CHECK(fe_labels_load(p, &L, err, sizeof err) == bad[i].s);
        CHECK(L.n == 0 && L.e == NULL);
        CHECK(strstr(err, bad[i].want) != NULL);
        if (!strstr(err, bad[i].want))
            fprintf(stderr, "  labels case %zu: \"%s\"\n", i, err);
    }
    p = write_file("dup_line.csv", "x/,bird\nx/,none\n");
    CHECK(fe_labels_load(p, &L, err, sizeof err) == FE_ERR_PARSE && strstr(err, "line 2"));

    char missing[200];
    snprintf(missing, sizeof missing, "%s/nope.csv", tmpdir);
    CHECK(fe_labels_load(missing, &L, err, sizeof err) == FE_ERR_OPEN);
    CHECK(strstr(err, "No such file") != NULL);
}

/* Repeated slashes: "a//b" is the same path as "a/b". */
static void test_slashes(void)
{
    char a[] = "data//frames///run/frame_1.ppm", b[] = "//x//", c[] = "plain/path", d[] = "";
    fe_squeeze_slashes(a);
    fe_squeeze_slashes(b);
    fe_squeeze_slashes(c);
    fe_squeeze_slashes(d);
    CHECK(strcmp(a, "data/frames/run/frame_1.ppm") == 0);
    CHECK(strcmp(b, "/x/") == 0 && strcmp(c, "plain/path") == 0 && strcmp(d, "") == 0);

    char err[256];
    fe_labels L = {0};
    CHECK(fe_labels_add(&L, "runs//a//", "bird", 1, err, sizeof err) == FE_OK);
    CHECK(fe_labels_add(&L, "runs/b//frame_2.ppm", "skip", 2, err, sizeof err) == FE_OK);
    CHECK(L.e[0].is_dir && strcmp(L.e[0].path, "runs/a/") == 0);
    CHECK(fe_labels_lookup(&L, "runs/a/frame_1.ppm") == FE_BIRD);   /* label had // */
    CHECK(fe_labels_lookup(&L, "runs//a//frame_1.ppm") == FE_BIRD); /* both had // */
    CHECK(fe_labels_lookup(&L, "runs/b/frame_2.ppm") == FE_SKIP);
    CHECK(fe_labels_lookup(&L, "runs/b//frame_2.ppm") == FE_SKIP);
    /* "runs/a/" and "runs//a//" are one entry: the second is a duplicate. */
    CHECK(fe_labels_add(&L, "runs/a/", "none", 3, err, sizeof err) == FE_ERR_PARSE);
    CHECK(strstr(err, "duplicate path (first on line 1)") != NULL);
    fe_labels_free(&L);

    /* A features CSV written from "run/" globs: run//frame_*.ppm (HW-FE-1). */
    fe_table t;
    const char *lp = write_file("s_labels.csv", "r1/,bird\nr2/,none\n");
    const char *fp = write_file("s_feat.csv", "path,status,fg\n"
                                              "r1//frame_1.ppm,ok,0.9\nr1/frame_2.ppm,ok,0.8\n"
                                              "r2//frame_1.ppm,ok,0.1\n");
    CHECK(fe_labels_load(lp, &L, err, sizeof err) == FE_OK);
    CHECK(fe_table_load(fp, &L, &t, err, sizeof err) == FE_OK);
    CHECK(t.nrows == 3 && t.n_unlabelled == 0);
    CHECK(t.nruns == 2 && strcmp(t.runs[0], "r1") == 0 && strcmp(t.runs[1], "r2") == 0);
    CHECK(t.run[0] == 0 && t.run[1] == 0 && t.run[2] == 1); /* r1// and r1/ are one run */
    fe_table_free(&t);
    fe_labels_free(&L);
}

/* ---------- feature table ---------- */

static void test_table(void)
{
    char err[256];
    fe_labels L;
    fe_table t;
    const char *lp = write_file("t_labels.csv", "r1/,bird\nr2/,none\nr1/frame_3.ppm,skip\n");
    CHECK(fe_labels_load(lp, &L, err, sizeof err) == FE_OK);

    const char *fp = write_file("t_feat.csv",
                                "path,status,w,h,fg,r1_area,mask,ms\n"
                                "r1/frame_1.ppm,ok,4,4,0.5,100,knn,9.1\n"
                                "r1/frame_2.ppm,ok,4,4,0.75,,knn,9.2\n"
                                "r1/frame_3.ppm,ok,4,4,0.9,50,knn,9.3\n"
                                "r2/frame_1.ppm,ok,4,4,0.1,7,knn,9.4\n"
                                "r2/frame_2.ppm,\"not a binary PPM (P6, maxval 255)\",,,,,,\n"
                                "r3/frame_1.ppm,ok,4,4,0.2,8,knn,9.5\n");
    CHECK(fe_table_load(fp, &L, &t, err, sizeof err) == FE_OK);
    CHECK(t.ncols == 8 && t.nrows == 3 && t.nruns == 2);
    CHECK(t.n_skip == 1 && t.n_dropped == 1 && t.n_unlabelled == 1 && t.saw_knn);
    CHECK(strcmp(t.runs[0], "r1") == 0 && strcmp(t.runs[1], "r2") == 0);
    CHECK(t.label[0] == FE_BIRD && t.label[1] == FE_BIRD && t.label[2] == FE_NONE);
    CHECK(t.run[0] == 0 && t.run[1] == 0 && t.run[2] == 1);
    CHECK(t.vals[0 * 8 + 4] == 0.5 && t.vals[1 * 8 + 4] == 0.75 && t.vals[2 * 8 + 4] == 0.1);
    CHECK(isnan(t.vals[1 * 8 + 5])); /* empty r1_area */
    CHECK(isnan(t.vals[0 * 8 + 0]) && isnan(t.vals[0 * 8 + 6])); /* path, mask: not numbers */
    CHECK(!fe_is_feature_column("path") && !fe_is_feature_column("ms") &&
          !fe_is_feature_column("mask") && fe_is_feature_column("fg"));
    fe_table_free(&t);
    CHECK(t.vals == NULL && t.nrows == 0);

    struct { const char *text, *want; fe_status s; } bad[] = {
        {"path,mask,rank,area\nr1/frame_1.ppm,knn,1,50\n", "not a crop_features frame CSV",
         FE_ERR_PARSE},
        {"path,status,fg\nr1/frame_1.ppm,ok\n", ":2: 2 fields, header has 3", FE_ERR_PARSE},
        {"path,status,fg\nr1/frame_1.ppm,ok,\"0.5\n", ":2: malformed CSV", FE_ERR_PARSE},
        {"", "empty file", FE_ERR_PARSE},
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        fp = write_file("bad_feat.csv", bad[i].text);
        err[0] = '\0';
        CHECK(fe_table_load(fp, &L, &t, err, sizeof err) == bad[i].s);
        CHECK(t.nrows == 0 && t.vals == NULL && t.colnames == NULL);
        CHECK(strstr(err, bad[i].want) != NULL);
        if (!strstr(err, bad[i].want))
            fprintf(stderr, "  table case %zu: \"%s\"\n", i, err);
    }
    char missing[200];
    snprintf(missing, sizeof missing, "%s/nope.csv", tmpdir);
    CHECK(fe_table_load(missing, &L, &t, err, sizeof err) == FE_ERR_OPEN);
    fe_labels_free(&L);
}

/* ---------- AUC, threshold, LORO ---------- */

static size_t make(fe_sample *s, const double *v, size_t n, fe_label l, uint32_t run)
{
    for (size_t i = 0; i < n; i++)
        s[i] = (fe_sample){v[i], l, run};
    return n;
}

static void test_auc_threshold(void)
{
    fe_sample s[16];
    fe_result r;
    size_t n;

    /* Perfect, bird higher. */
    n = make(s, (double[]){5, 6, 7}, 3, FE_BIRD, 0);
    n += make(s + n, (double[]){1, 2}, 2, FE_NONE, 1);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK(r.auc == 1.0 && r.dir == 1 && r.threshold == 3.5 && r.bacc_in == 1.0);
    CHECK(r.n_bird == 3 && r.n_none == 2);
    CHECK_NEAR(r.mean_bird, 6.0, 1e-12);
    CHECK_NEAR(r.sd_bird, 1.0, 1e-12); /* sample sd */
    CHECK(r.min_bird == 5 && r.max_bird == 7 && r.min_none == 1 && r.max_none == 2);

    /* Perfect, bird lower. */
    n = make(s, (double[]){1, 2}, 2, FE_BIRD, 0);
    n += make(s + n, (double[]){5, 6, 7}, 3, FE_NONE, 1);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK(r.auc == 1.0 && r.dir == -1 && r.threshold == 3.5 && r.bacc_in == 1.0);

    /* Identical distributions: no separation, no useful threshold. */
    n = make(s, (double[]){1, 2, 3}, 3, FE_BIRD, 0);
    n += make(s + n, (double[]){1, 2, 3}, 3, FE_NONE, 1);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK(r.auc == 0.5 && r.dir == 1);

    /* Ties, by hand: bird {1,2,2}, none {2,3}. Pairs bird>none: 0; ties: (2,2)x2 = 1 half.
     * P = 1/6, so separation 5/6 with bird lower. */
    n = make(s, (double[]){1, 2, 2}, 3, FE_BIRD, 0);
    n += make(s + n, (double[]){2, 3}, 2, FE_NONE, 1);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK_NEAR(r.auc, 5.0 / 6.0, 1e-12);
    CHECK(r.dir == -1);
    /* bird if v < t: t=1.5 -> TPR 1/3, TNR 1 -> 2/3; t=2.5 -> TPR 1, TNR 1/2 -> 3/4. */
    CHECK(r.threshold == 2.5);
    CHECK_NEAR(r.bacc_in, 0.75, 1e-12);

    /* Equal-best thresholds: the lowest wins. bird {2, 10}, none {0, 5}: t=1 and t=7.5
     * both give 0.75 for dir +1; AUC = 3/4. */
    n = make(s, (double[]){2, 10}, 2, FE_BIRD, 0);
    n += make(s + n, (double[]){0, 5}, 2, FE_NONE, 1);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK_NEAR(r.auc, 0.75, 1e-12);
    CHECK(r.dir == 1 && r.threshold == 1.0 && r.bacc_in == 0.75);

    /* One class only. */
    n = make(s, (double[]){1, 2}, 2, FE_BIRD, 0);
    CHECK(fe_evaluate(s, n, &r) == FE_ERR_TOO_FEW);
    CHECK(r.n_bird == 2 && r.n_none == 0 && isnan(r.auc));
    CHECK(fe_evaluate(s, 0, &r) == FE_ERR_TOO_FEW);
    CHECK(fe_evaluate(s, n, NULL) == FE_ERR_ARGS);
}

static void test_loro(void)
{
    fe_sample s[32];
    fe_result r;
    size_t n;

    /* Two bird runs (0, 1) and two none runs (2, 3), separable everywhere. */
    n = make(s, (double[]){8, 9}, 2, FE_BIRD, 0);
    n += make(s + n, (double[]){7, 10}, 2, FE_BIRD, 1);
    n += make(s + n, (double[]){1, 2}, 2, FE_NONE, 2);
    n += make(s + n, (double[]){3, 0}, 2, FE_NONE, 3);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK(r.bacc_loro == 1.0 && r.folds_used == 4 && r.folds_skipped == 0);

    /* A "recording artefact": each bird run differs from the none runs in its own
     * direction. In-sample AUC is still above 0.5, but a threshold learned on the
     * other runs fails on the held-out one. Bird runs: {10,11} and {-11,-10};
     * none runs: {0,1} and {2,3}. */
    n = make(s, (double[]){10, 11}, 2, FE_BIRD, 0);
    n += make(s + n, (double[]){-11, -10}, 2, FE_BIRD, 1);
    n += make(s + n, (double[]){0, 1}, 2, FE_NONE, 2);
    n += make(s + n, (double[]){2, 3}, 2, FE_NONE, 3);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK(r.bacc_in >= 0.75);
    CHECK(r.folds_used == 4);
    CHECK(r.bacc_loro <= 0.5);
    if (!(r.bacc_loro <= 0.5))
        fprintf(stderr, "  artefact case: bacc_in %.3f loro %.3f\n", r.bacc_in, r.bacc_loro);

    /* One run per class: every fold leaves a class out -> all skipped, LORO NaN. */
    n = make(s, (double[]){8, 9}, 2, FE_BIRD, 0);
    n += make(s + n, (double[]){1, 2}, 2, FE_NONE, 1);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK(r.auc == 1.0 && r.folds_used == 0 && r.folds_skipped == 2 && isnan(r.bacc_loro));

    /* Mixed run (both classes in one run) plus one more run of each. */
    n = make(s, (double[]){9}, 1, FE_BIRD, 0);
    n += make(s + n, (double[]){1}, 1, FE_NONE, 0);
    n += make(s + n, (double[]){8}, 1, FE_BIRD, 1);
    n += make(s + n, (double[]){2}, 1, FE_NONE, 2);
    CHECK(fe_evaluate(s, n, &r) == FE_OK);
    CHECK(r.folds_used == 3 && r.folds_skipped == 0 && r.bacc_loro == 1.0);
}

/* Missing values: what crop_feval does per column (NaN rows excluded, counted). */
static void test_missing(void)
{
    char err[256];
    fe_labels L;
    fe_table t;
    const char *lp = write_file("m_labels.csv", "b/,bird\nn/,none\n");
    const char *fp = write_file("m_feat.csv", "path,status,r1_area\n"
                                              "b/f1.ppm,ok,100\nb/f2.ppm,ok,\n"
                                              "n/f1.ppm,ok,\nn/f2.ppm,ok,5\n");
    CHECK(fe_labels_load(lp, &L, err, sizeof err) == FE_OK);
    CHECK(fe_table_load(fp, &L, &t, err, sizeof err) == FE_OK);
    fe_sample s[4];
    size_t m = 0, missing = 0;
    for (size_t i = 0; i < t.nrows; i++) {
        double v = t.vals[i * t.ncols + 2];
        if (isnan(v))
            missing++;
        else
            s[m++] = (fe_sample){v, t.label[i], t.run[i]};
    }
    fe_result r;
    CHECK(missing == 2 && m == 2);
    CHECK(fe_evaluate(s, m, &r) == FE_OK && r.n_bird == 1 && r.n_none == 1 && r.auc == 1.0);
    fe_table_free(&t);
    fe_labels_free(&L);
}

/* ---------- memory ---------- */

static void one_round(void)
{
    char err[256];
    fe_labels L;
    fe_table t;
    const char *lp = write_file("leak_labels.csv", "r1/,bird\nr2/,none\nr3/,bird\nr4/,none\n");
    if (fe_labels_load(lp, &L, err, sizeof err) != FE_OK)
        return;
    const char *fp = write_file("leak_feat.csv", "path,status,a,b\n"
                                                 "r1/f.ppm,ok,9,1\nr2/f.ppm,ok,1,\n"
                                                 "r3/f.ppm,ok,8,2\nr4/f.ppm,ok,2,3\n");
    if (fe_table_load(fp, &L, &t, err, sizeof err) == FE_OK) {
        fe_sample s[4];
        for (size_t i = 0; i < t.nrows; i++)
            s[i] = (fe_sample){t.vals[i * t.ncols + 2], t.label[i], t.run[i]};
        fe_result r;
        fe_evaluate(s, t.nrows, &r);
        fe_table_free(&t);
    }
    /* error paths after partial allocation */
    fp = write_file("leak_bad.csv", "path,status,a\nr1/f.ppm,ok,1\nr2/f.ppm,ok\n");
    fe_table_load(fp, &L, &t, err, sizeof err);
    fe_labels_free(&L);
    lp = write_file("leak_bad_labels.csv", "a/,bird\nb/,none\nc/,oops\n");
    fe_labels_load(lp, &L, err, sizeof err);
}

static void test_no_leaks(void)
{
    one_round(); /* warm-up */
    struct mallinfo2 m0 = mallinfo2();
    for (int i = 0; i < 50; i++)
        one_round();
    struct mallinfo2 m1 = mallinfo2();
    CHECK(m0.uordblks + m0.hblkhd == m1.uordblks + m1.hblkhd);
    if (m0.uordblks + m0.hblkhd != m1.uordblks + m1.hblkhd)
        fprintf(stderr, "  in-use bytes before %zu after %zu\n", m0.uordblks + m0.hblkhd,
                m1.uordblks + m1.hblkhd);
}

static void remove_tree(const char *dir)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[512];
    while (d && (e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        unlink(p);
    }
    if (d)
        closedir(d);
    rmdir(dir);
}

int main(void)
{
    snprintf(tmpdir, sizeof tmpdir, "/tmp/test_feval_XXXXXX");
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }
    test_split();
    test_labels();
    test_slashes();
    test_table();
    test_auc_threshold();
    test_loro();
    test_missing();
    test_no_leaks();
    if (!test_failures)
        remove_tree(tmpdir);
    else
        fprintf(stderr, "test_feval: files kept in %s\n", tmpdir);
    TEST_DONE("test_feval");
}
