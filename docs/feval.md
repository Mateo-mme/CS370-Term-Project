# Feature evaluation against hand labels (Phase 8, slice 3)

`build/crop_feval` joins a `crop_features` frame CSV with a labels file written by a person, and
reports how well **each feature on its own** separates bird frames from empty ones.

It is a measurement tool:
- It never labels new frames, and nothing in the pipeline uses its thresholds.
- It uses no models and no Python.
- Its output tells whoever builds the classifier which features are worth using.

## Usage
```sh
./build/crop_features --bg-dir=<bg run> <labelled runs>/frame_*.ppm > knn.csv
./build/crop_feval --labels=labels.csv knn.csv > knn_eval.csv     # summary on stderr
```

**Labels file** (`labels.csv`):
```
path,label
# blank lines and lines starting with '#' are ignored
data/frames/<empty run>/,none                    # trailing '/' = every frame directly in that run
data/frames/<bird run>/,bird
data/frames/<bird run>/frame_000007.ppm,skip      # a frame line overrides its run's line
```
- Labels are `bird`, `none` or `skip`. Comments go on their own line.
- Repeated slashes do not matter: `run//frame_000001.ppm` (as written by a `run/` glob) matches `run/`, both in the labels file and in the features CSV. Paths are otherwise compared as written, so use the same relative form (e.g. `data/frames/...`) in both.
- Use `skip` for frames where you cannot tell.
- Use `none` for frames of a bird run where the bird is out of view. Decide this by looking at the JPGs (`crop_frames --format=jpg`).
- Footage of a printed bird is labelled `bird`. Wherever results are reported, say **proxy**.

## Output (one row per feature, best separation first)
| Column | Meaning |
|---|---|
| `n_bird`, `n_none`, `n_missing` | Frames used per class. Missing means an empty field, e.g. `r1_*` when there are no regions; such frames are left out of that feature only |
| `mean_*`, `sd_*` | Per-class mean and sample standard deviation |
| `auc`, `dir` | AUC = max(P, 1−P), where P = P(random bird frame > random empty frame), with ties counted ½ (Mann-Whitney). 0.5 = useless, 1.0 = no overlap. `>` means bird frames score higher |
| `threshold`, `bacc_in` | The best single threshold and its balanced accuracy, (TPR+TNR)/2, **on the same frames it was chosen on**. This is optimistic |
| `bacc_loro`, `folds_used`, `folds_skipped` | Leave-one-run-out balanced accuracy (see below). Empty if it cannot be computed |

Skipped columns: `path`, `status`, `w`, `h`, `mask` and `ms`. Rows whose status is not `ok` are also skipped.

**On stderr:**
- frames used per label and per run
- frames that were unlabelled, skipped, or had a bad status
- label lines that matched no frame
- notes when LORO is impossible, and the KNN reminder below

**Exit codes:** 0 ok · 1 args · 2 file cannot be opened · 3 parse error (reported as `file:line: reason`) · 4 no bird or no none frame · 5 out of memory or a limit was hit (1 MiB per line, 64 columns, 10⁶ rows).

## Why leave-one-run-out (LORO)
Frames from one recording are nearly identical: the same light, exposure, and position of the hand or bird.
If a feature separates *recordings* for any reason, AUC and `bacc_in` will look perfect even though the feature knows
nothing about birds.

LORO works like this:
1. Hold out one recording.
2. Choose the direction and threshold on all the other recordings.
3. Score the held-out recording.
4. Repeat for every recording, then pool the predictions.

A fold is skipped when its training data lacks one of the classes. LORO therefore needs **at least 2 bird
runs and 2 empty runs**; more, with varied positions and lighting, is better.

The first real data shows why this matters. With one empty run and one proxy-bird run (HW-FX-2), 17–21 of the 35
features reach AUC 1.0 in every mask mode, including plain brightness (`mean_y`) and colour columns. All LORO
folds are skipped.

## Rules and limits
- **KNN:** frames used to build the background model (`--bg-dir`) must not be labelled. They are background
  by construction, which would make KNN look better than it is. The tool cannot detect this, so it only prints a reminder.
- **One feature at a time.** It finds no combinations; that is classifier work.
- **The threshold rule:** midpoints between distinct values; the lowest threshold wins a tie; the direction is fixed by AUC.
  If no threshold beats 0.5, `threshold` is empty, and LORO predicts `none` for that fold.
- **Missing values are dropped**, which can bias a feature. Compare `n_missing` between the classes.
- **The result is only as good as the labels**, and with proxy birds it measures "printed card" as much as "bird".

## API (`src/feval.h`)
- `fe_split_csv`: splits one RFC 4180 record in place.
- `fe_labels_load` / `fe_labels_add` / `fe_labels_lookup` / `fe_labels_free`: read the labels file and look up a frame's label.
- `fe_squeeze_slashes`: collapses repeated `/` in place; applied to label paths and frame paths.
- `fe_table_load` / `fe_table_free`: read a `crop_features` CSV, keeping only the labelled rows.
- `fe_auc_sorted`, `fe_best_threshold_sorted` and `fe_evaluate`: compute the AUC, the best threshold, and the per-class statistics plus LORO.
