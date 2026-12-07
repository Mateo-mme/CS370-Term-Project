# Physical hardware validation results

Platform: Pi 3 Model B Rev 1.2, kernel 6.18.50+rpt-rpi-v8, libgpiod 2.2.1.

| Date       | Test      | Command (abridged) | Observed | Result |
|------------|-----------|--------------------|----------|--------|
| 2026-10-28 | probe     | `--probe`, irq and poll | Lines 23/24/26 requested; PIR=0 and ECHO=0 idle over 6 runs | pass |
| 2026-10-28 | HW-PIR-3  | `timeout -s INT 3 crop_guard --mode=irq` | Clean exit at 3.006 s with summary; CPU user 1 ms + sys 9 ms | pass |
| 2026-10-28 | HW-PIR-3  | `timeout -s INT 3 crop_guard --mode=poll` | Clean exit at 3.006 s; 2996 samples, 1 overrun; CPU user 16 ms + sys 53 ms | pass |
| 2026-10-28 | HW-PIR-1  | poll, 1 ms, 60 s | 59 897 samples, 56 overruns, **0 motion events**, store_errors=0. Not confirmed that anyone waved during this window | **inconclusive, rerun** |
| _pending_  | HW-PIR-2  | irq hand-wave | | |
| 2026-10-28 | ranging smoke | `--range-ms=100 --duration-s=3`, irq then poll | 30/30 readings in each mode, 0 timeouts. irq ok rows: 53.1–59.2 cm (mean 55.4). poll: 57.4–58.1 cm (mean 57.4). 5–6 rows per run ≈410 cm with `echo_ok=0` | pass (works); accuracy untested |
| 2026-10-28 | ranging, alternating | `--range-ms=60 --duration-s=2`, irq/poll × 3 rounds | sd per round 0.12–1.34 cm in **both** modes, with no consistent winner (uncontrolled scene). At 60 ms, 40–70 % of pings had no echo vs. ~17 % at 100 ms | observation |
| 2026-10-28 | integrated idle | default `--range=motion`, 5 s, irq and poll | 0 rows, 0 TRIG pulses, 0 PIR edges in both modes; poll: 4972 samples, 12 overruns | pass (no false pings/threats) |
| 2026-10-28 | integrated, always | `--range=always --duration-s=2` | 20/20 distances, 0 threats (no motion) | pass |
| 2026-10-28 | stimulus tool | `stimulus --count=200 --min-ms=5 --max-ms=10` (no receiver) | Gaps 5.09–10.04 ms (after the fix below); mean write 6.4 µs | pass |
| 2026-10-28 | idle CPU (preliminary) | receiver `--pir-pin=6 --range=off`, 5 s, no stimulus | irq 0.049 %; poll 100 µs 12.53 %; poll 1 ms 1.93 %; poll 10 ms 0.34 % | observation (the full benchmark replaces this) |
| 2026-10-28 | HW-BENCH-0 | GPIO5→GPIO6 jumper | Before fitting: GPIO6 read 1 for GPIO5 = 0. After fitting: GPIO6 followed 1, 0, 1, 0 | pass |
| 2026-10-28 | HW-BENCH-1 | `make bench` (1000 edges × 4 configurations) | 3998/4000 matched, 0 spurious; 2 missed at poll 10 ms (a short pulse during a loop stall). See `results/README.md` | pass, with findings |
| 2026-10-28 | HW-PIR-0  | `gpiomon -c gpiochip0 26` while waving (run by user) | No edges printed | **fail** |
| 2026-10-28 | PIR diagnosis | `gpioget -b pull-up/pull-down` on GPIO26, then on every free GPIO (4, 7–22, 25–27) | GPIO26 follows the bias (1 with pull-up, 0 with pull-down), so it is floating and not driven. Every other free GPIO is also floating, including GPIO7 (physical pin 26, ruling out a BCM/physical mix-up) | PIR OUT is not driving any header pin: check its power and wiring |
| 2026-10-28 | PIR recheck after rewiring to 4/39/37 and then swapping wires | Pull-up/pull-down test on GPIO26 and all free GPIOs, uptime 3–5 min (past warm-up) | Still floating; no free GPIO driven | **fail** |
| 2026-10-28 | PIR live monitor | `timeout 60 gpiomon -b pull-down -c gpiochip0 26`; the user was asked to wave | 0 edges in 60 s (the transcript doesn't confirm that anyone was waving during the window) | **fail**: next step is to measure the module's VCC–GND and OUT–GND with a multimeter |
| 2026-10-28 | PIR via RPi.GPIO, no pull (user's `~/pir.py`, BOARD 37 = GPIO26) | `GPIO.setup(37, GPIO.IN)`, so bias is off | Printed "Motion Detected!" when the user waved | **false positive**: a floating input picks up noise from a nearby hand |
| 2026-10-28 | `crop_guard` 60 s, irq, integrated (as-is bias) | `--mode=irq --duration-s=60` | 0 PIR edges; 2 stray ECHO edges at startup, ignored as intended | fail |
| 2026-10-28 | `gpiomon -b pull-down` on GPIO7 and GPIO26, 90 s | rules out a BOARD/BCM pin mix-up | 0 edges (user activity in the window not confirmed) | fail |
| 2026-10-28 | `crop_guard` 40 s, irq, **pull-down fix**, run by the user while waving | `--duration-s=40 --out=data/hw_int_irq.csv` | Header only, 0 PIR edges | fail |
| 2026-10-28 | RPi.GPIO **with PUD_DOWN** on BOARD 37, run by the user while waving | prints the level every 0.5 s for 20 s | All 0 | **fail: confirms the PIR is not driving GPIO26.** Next: multimeter at the module (VCC–GND ≈ 5 V; OUT–GND 0 → 3.3 V on motion), or swap in another PIR module |
| 2026-10-28 | PIR after a physical fix by the user (what changed is not yet recorded) | same RPi.GPIO PUD_DOWN check on BOARD 37 | User reports that it now detects when they wave | pass (user-reported); `crop_guard` HW-PIR-1/2 and HW-INT-1 still to run |
| _pending_  | HW-INT-1  | walk-up threat, irq and poll | | |
| _pending_  | HW-RNG-1  | tape-measured target, 10/30/50/100 cm | | |
| _pending_  | HW-RNG-2  | no target | | |
| _pending_  | HW-RNG-3  | multimeter on GPIO24 | | |

## Camera (Phase 7)

Platform for these runs: kernel 6.18.65+rpt-rpi-v8, rpicam-apps 1.15.0, libcamera 0.8.0.

| Date       | Test      | Command (abridged) | Observed | Result |
|------------|-----------|--------------------|----------|--------|
| 2026-12-06 | HW-CAM-0  | `rpicam-hello --list-cameras` | `0 : ov5647 [2592x1944 10-bit GBRG]`, 4 modes (640x480 @ 62.5 fps to 2592x1944 @ 15.6 fps) | pass |
| 2026-12-06 | still capture (run by user) | `rpicam-still -n -t 2000 -o ~/camtest/test.jpg` | "Device timeout detected", `Failed to queue buffer: Input/output error`. The kernel log showed `ov5647 10-0036: i2c read error ... = -5` and `stream on failed`. Pi power fine (`get_throttled=0x0`) | **fail**: the sensor stopped answering on I²C (ribbon cable). The user then got the camera working (reported); what was changed is not recorded |
| 2026-12-06 | HW-CAM-1  | `crop_cam --check` | `camera available: 0 : ov5647 ...`, query 285 ms, exit 0 | pass |
| 2026-12-06 | HW-CAM-2  | `crop_cam --record --duration-s=5 --mkdir --verify` | `cam_20261206T234802_000.h264`, 2 449 026 B, elapsed 8837 ms, ffprobe 147 frames; no `.part` left | pass (not yet viewed by a person) |
| 2026-12-06 | HW-CAM-3  | `--duration-s=5 --repeat=10 --gap-ms=500 --verify` | 10/10 saved, distinct names, 2.51–2.53 MB, elapsed 6634–6939 ms, **151 frames each**; `pgrep rpicam-vid` = 0 afterwards | pass |
| 2026-12-06 | HW-CAM-4  | `--record --duration-s=20`, SIGINT after 5 s | "recording interrupted: stopped on request after 5137 ms", exit 13, no rpicam-vid left, `.part` 1 587 090 B decodes to 95 frames | pass |
| 2026-12-06 | HW-CAM-5  | the five fault commands | `--camera=1` → exit 3; missing probe utility → 2; missing recorder → 2 (no files left); missing directory → 5; read-only directory → 6. Each printed its specific reason | pass |

## Frame extraction (Phase 8, slice 1)

Real ffmpeg 7.1.5 on the Pi. Only runs with actual output are recorded.

| Date       | Test      | Command (abridged) | Observed | Result |
|------------|-----------|--------------------|----------|--------|
| 2026-12-07 | HW-FRM-1  | `crop_frames data/video/cam_20261206T234802_000.h264` (5 s recording, default 1000 ms, width 640) | "5 frame(s) -> data/frames/cam_20261206T234802_000_20261207T002338_000 (elapsed 3335 ms)", exit 0. Five files of 921 615 B each; header `P6\n640 480\n255\n`; `ffmpeg.log` empty; no `.part` left | pass (frames not yet viewed by a person) |
| 2026-12-07 | HW-FRM-2  | `crop_cam --record --duration-s=1`, then `crop_frames` at 1000 ms and at `--interval-ms=200` | Recording `cam_20261207T002351_000.h264`, 317 697 B; ffprobe decodes only **21 frames (≈0.7 s at 30 fps)**: a "1 s" recording is shorter than 1 s. 1000 ms → 1 frame (1457 ms); 200 ms → 4 frames (1924 ms); exit 0 | pass |
| 2026-12-07 | HW-FRM-3  | `crop_frames data/video/nope.h264` | "input video does not exist: … No such file or directory", exit 2 | pass |
| 2026-12-07 | HW-FRM-4  | a text file named `fake.h264`; a 0-byte `empty.h264` | text: ffmpeg exit 69, "Nothing was written into output file…", reported as "ffmpeg exited with an error", exit 9, `.part` kept; empty: "input video is empty: 0 bytes", exit 3 (ffmpeg not started) | pass |
| 2026-12-07 | HW-FRM-5  | `--dir=/proc/frames`; `--dir=<chmod 555 dir>` | "frames directory cannot be created", exit 6; "frames directory not writable: Permission denied", exit 7 | pass |
| 2026-12-07 | HW-FRM-6  | 3 videos (5 s, 5 s, short), run twice into one directory | Both runs: "3 ok, 0 failed, 11 frame(s) total". 6 distinct run directories; all 11 run-1 frame files unchanged (name, size, mtime); `sha256sum -c` of the 3 source videos OK. The runs fell in different seconds, so the same-second sequence number (`_001`) was exercised only by the mock test | pass |
| 2026-12-07 | HW-FRM-7  | `--ffmpeg-bin=/nonexistent/ffmpeg` | "frame-extraction utility (ffmpeg) not available: … No such file or directory", exit 5 | pass |
| 2026-12-07 | JPG output | `--format=jpg --width=0` | 5 frames; `file`: JPEG 1296x972 | pass |
| 2026-12-07 | Phase 7 regression | `crop_cam --check`; `crop_cam --record --duration-s=5 --verify` | camera available, exit 0; saved 2 511 566 B, 151 frames, exit 0 | pass |
| 2026-12-07 | timing | the runs above | 5 s recording → 5 PPM frames at 640 px in 3.1–3.3 s of wall time (software H.264 decoding on the A53s) | observation |

## Visual features (Phase 8, slice 2)

Measurements only (no classifier). Only runs with actual output are recorded.

| Date       | Test      | Command (abridged) | Observed | Result |
|------------|-----------|--------------------|----------|--------|
| 2026-12-07 | HW-FX-1   | `crop_features --mask=otsu` and `--mask=sauvola` on the 10 PPM frames in `data/frames/` (3 runs, dark indoor desk scenes, **no bird**) | All `ok`, exit 0. mean_y 21.1–29.5, sd 24.9–29.9, dark_frac 0.37–0.57, edge_frac 0.008–0.012. Otsu: t 33–38, fg 0.21–0.41, 11–15 regions, largest 53 663–79 033 px. Sauvola: fg 0.15–0.24, 57–99 regions, largest 12 704–20 298 px, compactness 0.012–0.036. 107–158 ms/frame | pass (values in range; masks noisy on these dark frames) |
| 2026-12-07 | HW-FX-2 (smoke only) | `--bg-dir=<run 002338>` (5 frames), applied to frame 3 of that run and to a frame of a different recording | Same run: fg 0.0003, 0 regions, 64 ms. Other recording (scene and light changed): fg 0.456, 32 regions. Not the planned empty/bird test: no bird recording yet | observation |
| 2026-12-07 | HW-FX-3 (synthetic part) | all-grey (128) and all-black 640×480 PPMs | Both `ok`: sd 0, edge 0, fg 0, 0 regions (Sauvola). Lens-covered recording not yet done | pass (partial) |
| 2026-12-07 | HW-FX-4   | text `.ppm`, truncated PPM (5000 B), a JPG frame, missing path, with 2 valid frames in the same run | "not a binary PPM (P6, maxval 255)", "image data truncated", "not a binary PPM…", "image missing or unreadable: No such file or directory"; valid frames still processed; every row 41 columns; exit 2 (last failure) | pass |
| 2026-12-07 | Regression | `crop_cam --check`; `crop_cam --record --duration-s=5 --verify`; `crop_frames` on it; `crop_features` on its frames | camera available, exit 0; 2 512 813 B, 151 frames, exit 0; 5 frames (3243 ms), exit 0; 5 rows `ok`, 110–122 ms/frame | pass |
| 2026-12-07 | HW-FX-5   | valgrind 3.24.0, `--leak-check=full --error-exitcode=99`: `crop_features` with `--mask=otsu` and `--mask=sauvola` (3 real frames, grey PPM, text `.ppm`, truncated PPM, JPG, missing path); `--bg-dir=<run 002338> --regions` (KNN: 5-frame model, 2 real frames, text `.ppm`, grey PPM); `--bg-dir` with no `frame_*.ppm`; `tests/unit/test_imgfeat` | Every run: "All heap blocks were freed -- no leaks are possible", "ERROR SUMMARY: 0 errors". Exit codes were crop_features' own (2, 2, 3, 2 = last failure), not valgrind's 99; test_imgfeat printed "ok", exit 0 | pass |
| 2026-12-07 | HW-FX-2 (**proxy bird**) | Fixed camera, dark room. Background: `cam_20261207T013231_000` (10 s, empty; 20 of 21 frames at 500 ms). Held-out empty: `cam_20261207T013514_000` (5 s, 10 frames). Bird: `cam_20261207T013827_000` (15 s, 32 frames): a **printed photo of a cardinal held by hand** in front of the scene. `crop_features --bg-dir=<background>` (KNN, frame and `--regions` rows), `--mask=otsu`, `--mask=sauvola` on held-out + bird frames. CSVs: `data/features/hwfx2_20261207/` | Mean per frame, empty → bird. **KNN**: fg 0.026 (0.0260–0.0265) → 0.257 (min 0.252); regions 4–6 → 23–34; largest 3 017 → 39 597 px. **Otsu**: fg 0.45 → 0.48; regions 9–14 → 19–28. **Sauvola**: fg 0.15 → 0.20; regions 48–62 → 61–91. Frames viewed by a person: KNN's largest region is the card (frame 1: x 223–637, y 30–289) or card + hand (frame 20: x 0–599), not the bird's outline; its shape is compactness ≈0.02, fill ≈0.3, aspect up to 2.3. The 2.6 % residual on empty frames lies near the mouse/lamp (x ≈438–597, y ≈156–297), likely flicker/auto-exposure. Mean saturation 0.65 → 0.46–0.52 (grey print). 100–170 ms/frame; all exit 0 | observation: KNN separates empty vs. changed scene with no overlap; Otsu/Sauvola do not in this dark scene. Not a detection result (one scene, proxy, human labelling) |

Not yet run: HW-FX-2 with a real bird, the lens-covered frame.

## Feature evaluation (Phase 8, slice 3)

| Date       | Test      | Command (abridged) | Observed | Result |
|------------|-----------|--------------------|----------|--------|
| 2026-12-07 | HW-FE-1 (smoke, **proxy**, 1 run per class) | `crop_feval --labels=labels.csv` on the HW-FX-2 CSVs (`data/features/hwfx2_20261207/{knn,otsu,sauvola}.csv`); labels: run 013514 → none (10 frames), run 013827 → bird (32 frames); outputs `*_eval.csv` there | All exit 0. AUC = 1.0 for 20 (KNN), 21 (Otsu), 17 (Sauvola) of 35 features, including `mean_y`, `mean_sat` and hue columns, i.e. anything that differs between two recordings. Mask features: KNN fg_frac 0.026 → 0.257, AUC 1.0; **Otsu fg_frac 0.453 → 0.477, AUC 0.997; Sauvola fg_frac 0.150 → 0.203, AUC 1.0**. LORO: 0 folds used, 2 skipped (needs ≥ 2 runs per class) | observation. **Correction to HW-FX-2:** Otsu/Sauvola foreground does shift consistently on this pair; the earlier "do not separate" was judged by eye from the size of the shift. With one run per class, AUC cannot rank features; HW-FE-1 proper needs ≥ 3 runs per class |
| 2026-12-07 | HW-FE-2   | a bad label (`maybe`); a truncated features row; a `--regions` CSV; a missing file | "…bad_labels.csv: line 2: label must be bird, none or skip, not "maybe"" exit 3; "…short.csv:4: 3 fields, header has 41" exit 3; "…knn_regions.csv:1: not a crop_features frame CSV …" exit 3; "…nope.csv: No such file or directory" exit 2 | pass |
| 2026-12-07 | HW-FE-2 (valgrind) | valgrind 3.24.0 `--leak-check=full --error-exitcode=99` on the 3 evaluations, the 4 error cases above, and `test_feval` | every run: "All heap blocks were freed", "ERROR SUMMARY: 0 errors"; exit codes 0/3/3/3/2 are crop_feval's own | pass |
| 2026-12-07 | HW-FE-1 (**proxy birds**) | Fixed camera, brighter scene (textured wall + desk). 6 × 10 s runs, interleaved: empty 034708 (used **only** as KNN background, not labelled for KNN), bird 035213 (cardinal print, centre), empty 035417, bird 035533 (second print, left), empty 035727, bird 035817 (second print, right). `crop_frames --interval-ms=500` → 21 frames each; all 126 frames viewed: bird in view in all 63 bird frames, propped up with no hands; empty frames clean, so no frame overrides. `crop_features` (KNN on 5 runs; Otsu and Sauvola on all 6), `crop_feval` with `labels.csv` (5 runs) and `labels_all6.csv`. Files: `data/features/hwfe1_20261207/` | All exits 0; 105 labelled frames (63 bird / 42 none), LORO 5 of 5 folds used (6 of 6 with all6). **Mask features (bird vs none mean; AUC; LORO bacc):** KNN fg_frac 0.55 vs 0.057, 1.0, 1.0; KNN r1_fill 1.0/1.0; KNN n_regions 0.86/**0.45**. Sauvola fg_frac 0.074 vs 0.0077, 1.0/1.0; Sauvola n_regions 1.0/0.98. **Otsu fg_frac 0.29 vs 0.34, 0.67/0.50** (fails). **AUC ≠ LORO:** KNN hue180 (AUC 1.0, LORO 0.84) and KNN r1_aspect (1.0 / 0.76) separate recordings, not classes. Global features (mean_b 67 vs 107, hue90 0.17 vs 0.64, edge_frac 0.077 vs 0.113, dark_frac) reach LORO 1.0 too: the prints cover a large part of a plain, textured wall | observation, not detection accuracy. Confounds: every "bird" is a large flat print with dark borders and a smooth surface, so global colour/edge/dark features measure "print over wall"; only 2–3 runs per class; frames within a run are near-identical (effective n = 5 runs). Supports KNN or Sauvola fg_frac over Otsu in this scene. A real, small bird is still needed |
| 2026-12-07 | HW-FE-1 (operator error, recorded) | first evaluation with run paths ending in `/`, so frames became `run//frame_*.ppm` | crop_feval: "0 frame(s) used … unlabelled=105", a "matched no frame" warning per label line, exit 4; re-run with clean paths as above | tool behaved as designed; paths are compared literally, so `a//b` ≠ `a/b` |
| 2026-12-07 | HW-FE-1 follow-up | after the fix that treats `a//b` as `a/b`: `crop_features --mask=sauvola` on 5 frames, 4 of them given as `run//frame_*.ppm`, then `crop_feval --labels=hwfe1/labels.csv`; also the 3 HW-FE-1 evaluations again | "5 frame(s) used: bird=2 none=3 … unlabelled=0"; the `/` and `//` frames of run 035417 counted as one run (none=2); exit 0. The 3 HW-FE-1 eval CSVs are byte-identical to before. valgrind: all heap blocks freed, 0 errors | pass |

Not yet run: HW-FE-1 with a real bird.

## Integrated system (integration slice 1)

| Date       | Test      | Command (abridged) | Observed | Result |
|------------|-----------|--------------------|----------|--------|
| 2026-12-07 | HW-INT-2 (**proxy bird** in view) | `./build/crop_investigate` (defaults: 3 s clip, 500 ms frames, Sauvola rule) | record ok after 5617 ms (1 438 772 B); 6 frames after 8126 ms; fg_frac 0.0771–0.0793 in all 6; verdict **bird** (6/6 ≥ 0.04) after 8755 ms; exit 0. Frame viewed: the printed catbird from HW-FE-1 on the desk | pass (correct on a proxy; not evidence for real birds) |
| 2026-12-07 | HW-INT-3 (idle) | `crop_guard --probe`; `crop_guard --investigate --duration-s=8` with nobody moving | probe PIR=0 ECHO=0; worker path resolved to `build/crop_investigate`; 0 PIR edges, 0 ranges, 0 investigations; results file has header only; exit 0 | pass (startup and idle only) |

Not yet run: HW-INT-1, the motion scenarios of HW-INT-3, HW-INT-4 and HW-INT-5 (all need a person moving in front of the PIR).

## Notes

- **Stimulus spacing bug (found on hardware, fixed):** the first version
  scheduled edges at absolute times, so a late wake-up (several ms for the first
  edge, about 1.6 ms once later) squeezed the next gap to 0.12 ms, below the
  minimum. Edges are now spaced from the previous *actual* edge time.

- **Pull-down on inputs (fix, 2026-10-28):** `gpio_libgpiod` now requests its
  inputs with the internal pull-down. Before the fix, an unconnected or dead
  PIR left GPIO26 floating, and noise (for example a hand moving near the
  wires) could be stored as motion. Verified afterwards: probe PIR=0 at rest;
  ranging 20/20 (mean 54.8 cm); benchmark loopback 40/40 in irq and poll.
- **PIR not connected or not powered (diagnosed 2026-10-28):** no PIR edge has
  appeared in any run, `gpiomon` showed nothing while waving, and GPIO26 floats
  (it follows the internal pull). A powered push-pull PIR output (HC-SR501,
  AM312) holds the line low when idle, so it would read 0 even with the pull-up.
  Quick check after rewiring: `gpioget --numeric -b pull-up -c gpiochip0 26` should print 0.

- **≈410 cm `echo_ok=0` rows:** these come from the HC-SR04 clone itself. When
  no reflection returns, it still holds ECHO high for about 23.9 ms. The pipeline
  classifies these as out of range, as intended.
- **Ranging interval:** use `--range-ms=100` or more. At the 60 ms datasheet
  minimum, late reflections from the previous ping cause many missed echoes.
- **CPU, ranging at 100 ms for 3 s:** irq used user 11 ms + sys 2 ms; poll
  used user 130 ms + sys 228 ms (176 358 busy ECHO reads, 30 PIR overruns).
  These are single runs; Phase 5 makes the proper measurement.
