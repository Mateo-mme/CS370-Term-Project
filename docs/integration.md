# Integration slice 1: sensors decide, camera captures, rule classifies

`crop_guard --investigate` joins the existing parts into one system:

```
PIR motion ──gates──► HC-SR04 ranging (RANGE_ON_MOTION, every --range-ms)
      │                     │
      └──── both agree? ◄───┘   inv_policy (src/investigate.c)
                 │ yes
                 ▼
   child process crop_investigate (src/investigate_main.c)
     record --clip-s ─► frames every 500 ms ─► Sauvola fg_frac per frame ─► rule
                 │
                 ▼
   one row in data/investigations.csv (sensor + camera + verdict)
```

## The combined decision (both sensors)
An investigation starts only when **all** of these hold:
1. The PIR's committed state is **motion**. While the PIR is quiet the HC-SR04 is not even triggered, so the PIR gates the distance sensor.
2. `--confirm` (default 2) **consecutive** valid echoes fall in `[--min-cm, --alert-cm]` (defaults 20 and 200 cm). The distance sensor confirms that the motion is a nearby object:
   - Motion far away, beyond `--alert-cm`, is ignored.
   - Readings below `--min-cm` (something on the sensor) are ignored.
   - A single stray echo is not enough.
   - A timeout, an invalid echo or an out-of-band reading resets the count.
3. No investigation is running, none has started yet in this motion episode, and `--cooldown-s` (default 30) has passed since the last one ended.

The existing `threat` row (the first close echo during motion) is unchanged. The decision lives in pure code (`inv_on_event`), tested without hardware.

## The investigation (child process)
`crop_guard` starts `crop_investigate --clip-s=N` with `proc_spawn` (fork/execvp; no shell). It keeps reading both sensors while the child runs:
- The pipeline's tick hook checks the child with `waitpid(WNOHANG)`, at most every 50 ms.
- A watchdog sends SIGINT after `clip + 60 s`, then SIGKILL 3 s later.
- **When the run ends:**
  - If `--duration-s` ran out, `crop_guard` waits for a running investigation to finish.
  - On Ctrl-C or SIGTERM, it interrupts the investigation and records `interrupted`.

The worker reuses the existing code unchanged:

| Step | Code |
|---|---|
| Record | `cam_record`, into `data/video/` |
| Extract frames | `frames_extract`, 500 ms apart, into `data/frames/` |
| Features per frame | `fx_load_ppm` + `fx_compute`, Sauvola mask |
| Decide | `cls_sauvola_rule` (`src/classify.c`) |

It prints `result.<key>=<value>` lines, which go to `data/investigations/<inv_id>.log` together with its progress. Its exit codes are: 0 ok · 1 args · 2 camera · 3 frames · 4 features · 5 interrupted.

## The provisional rule (`src/classify.c`)
- **The rule:** "bird" if at least 2 frames were analysed and at least half have Sauvola `fg_frac ≥ 0.04`. It is "no_bird" otherwise, and "unknown" if fewer than 2 frames were analysed.
- **Where it comes from:** HW-FE-1, where `crop_feval` picked a 0.03985 threshold with leave-one-run-out accuracy 1.0. That data is **one scene with printed birds**, so the rule is a measured starting point, not a trained classifier.
- **It accepts any dark object** large enough near the camera: a hand, a bag, a shadow.
- **Replacing it:** swap `cls_sauvola_rule` for Juan's classifier and keep its result struct.

## Multi-feature classifier (`src/classify.c`, branch `juan/classifier`; tested, **not wired in**)

`cls_multi_classify` lives alongside `cls_sauvola_rule`, which is unchanged. `crop_investigate` still calls only the old rule, and `investigations.csv` is unchanged. Own C code only: no ML library and no trained or downloaded model.

**Why:** the old rule called a hand at ≈16 cm a bird (HW-INV-3 D, 4th run: fg 0.0278 … 0.0805, 5/6 frames) and missed a print that arrived at the end of the clip (HW-INV-3 C, run 1: 2/6 → no_bird).

**Input per frame:** `cls_frame`, built from `crop_features`' measurements by `cls_frame_from_fx`:
- fg_frac;
- for the largest region (r1): area, bounding box, fill, aspect;
- `skin_frac`: the share of r1's pixels inside a hue × saturation box, taken from imgfeat's `r1_hs[36][10]` histogram (10° × 0.1 bins). A bin counts when its centre is inside the box; the hue range may wrap past 360°. Grey pixels never count as skin.

**Frame gates (`cls_frame_check`), first failure wins:**
1. `fg_frac ≥ fg_min`.
2. If any region gate is set, the frame must have a region.
3. fill in range.
4. aspect in range.
5. `skin_frac ≤ skin_max`.
6. Size:
   - **With a valid HC-SR04 distance** (finite and > 0): `len_cm = max(w_px, h_px) · (d + cam_offset_cm) / f`, where `f = focal_px · w / focal_ref_w`, must lie in `[len_min_cm, len_max_cm]`. If the size gate is set but `focal_px ≤ 0` or `d + offset ≤ 0`, the frame is a configuration error.
   - **Without one (image-only fallback):** `area / (w·h)` must lie in `[area_frac_min, area_frac_max]`.

**Clip rule (option D):**
- **unknown** if there are 0 frames, fewer than `min_frames`, more than 64, or any configuration error;
- otherwise **bird** iff `n_pass ≥ min_share · n` **and** (a run of ≥ `k_consec` passing frames **or** a run of ≥ `k_end` passing frames ending at the last frame);
- otherwise **no_bird**.

`k_end < k_consec` accepts a subject that arrives late without accepting a single noisy frame. The result also records each frame's reason (`why[]`), `len_cm[]`, `first_pass`, `longest_run` and `end_run`. The rule name is `multi1:dist` or `multi1:img`.

**Defaults: no more permissive than the old rule.**
- `fg_min 0.04`, `min_share 0.5` and `min_frames 2` are copied from `cls_params_default` (HW-FE-1). `k_consec = k_end = 1`.
- Every other gate is open: fill 0–1, aspect 0–∞, skin_max 1, length 0–∞, area 0–1, `focal_px 0` (unknown).
- At these defaults the verdict is identical to `cls_sauvola_rule`'s, and `test_multi_never_more_permissive` checks this.
- Every value carries a TODO comment. They are set from the HW-CLS clips recorded after the soak; no value was taken from outside the repo.

**What the real data shows** (`test_multi_hw_inv3_d`, values from `tests/hw/RESULTS.md`):
- **D rerun** (hand, fg 0.0079, 0.0139, 0.0594, 0.0519, 0.0186, 0.0086): no_bird at the defaults, but **bird** once late arrivals are allowed with `k_consec 2`.
- **D 4th run:** bird for any `k ≤ 5`. fg and the clip rule cannot reject the hand, so being lenient on late arrivals has to be paid for with the fill, aspect, skin and size gates.
- All other tests use synthetic feature structs, labelled as such.

**Not done yet:**
1. An offline runner: apply `cls_multi_classify` to a folder of frames with a given distance, and print each frame's reason, the length and the verdict.
2. Calibration from the HW-CLS clips: `focal_px` and `cam_offset_cm` from a clip of an object of known size, then every gate range.
3. Wiring: the worker calls `cls_multi_classify`, and `investigator.c` passes `--distance-cm` from the trigger (motion-only triggers have no distance and use the image-only path).
4. No real bird has been recorded: every positive so far is a printed proxy.

## Unified result (`data/investigations.csv`, one row per investigation, fsync'd)
| Group | Columns |
|---|---|
| Identity | `event_id` (1, 2, 3, … across restarts; added in slice 2, see `docs/logging.md`), `inv_id`, `log` (the worker's log) |
| PIR + HC-SR04 | `t_motion_mono_ns` (episode start), `t_trigger_mono_ns` and `t_trigger_wall` (the confirming echo), `trigger_distance_cm`, `close_readings` |
| Supervision | `spawn_latency_ms` (trigger → worker started), `total_ms` (trigger → result), `status`, `worker_exit` |
| Classifier | `verdict`, `rule`, `n_frames`, `n_fg_frames`, `mean_fg_frac`, `max_fg_frac` |
| Camera | `video`, `frames_dir` |

**Status values:**
- `ok`
- `camera_error`, `frames_error`, `features_error`, `args_error`
- `spawn_error` (the worker could not be started)
- `timeout` (watchdog)
- `crashed` (killed by a signal)
- `interrupted`
- `bad_output` (exit 0 but no result)
- `worker_error`

Failed investigations are recorded too. The sensor CSV (`--out`) keeps its 7 columns, and without `--investigate` it is byte-identical to before; the mock test checks this.

## Usage
```sh
./build/crop_guard --investigate                       # defaults above, until Ctrl-C
./build/crop_guard --investigate --duration-s=120 --alert-cm=150 --confirm=3 --cooldown-s=20
./build/crop_investigate --clip-s=3                    # the worker alone, by hand
```

## Known limits
- **Latency.** Capture starts only after the decision: about `confirm × --range-ms` after motion starts (≈200 ms with the defaults), plus rpicam-vid's own start-up. The worker alone took 5.6 s for a 3 s clip, so start-up is significant. A bird that leaves within about a second is missed. M2's target (90 % of captures within 1 s) is not yet measured; a pre-trigger buffer is future work.
- **One investigation at a time**, at most one per motion episode, then the cooldown. The sensors still log everything in between.
- **Orphaned recorder.** If the watchdog has to SIGKILL the worker, a recorder or ffmpeg the worker started may keep running until its own time limit, because each child gets its own process group. The normal path (SIGINT) stops them through the worker.
- **The rule's evidence is proxy-only** (see above).
