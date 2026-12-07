# Physical hardware validation

These checks need the real Pi 3B and sensors (wiring: `docs/wiring.md`). They
are **manual** and are **not** run by `make test`. Record every run in
`RESULTS.md` with the date, the command, what you observed, and pass/fail.

## Test categories

| Category      | Location      | Hardware                      | How it runs        |
|---------------|---------------|-------------------------------|--------------------|
| Software-only | `tests/unit/` | none; does not link any GPIO backend | `make test-unit` |
| Mocked HW     | `tests/mock/` | none; scripted `gpio_mock` with a virtual clock, `fake_rpicam` in place of the camera, `fake_ffmpeg` in place of FFmpeg | `make test-mock` |
| Physical HW   | `tests/hw/`   | Pi 3B + PIR + HC-SR04 (+ OV5647 for HW-CAM) | by hand, this file |

`make test-unit` and `make test-mock` pass without hardware. They do not show
that the sensors work; only the checks below do.

## PIR (motion)

The PIR module needs about 60 s after power-up to settle. Its *Time* pot sets
how long OUT stays high after motion, and after OUT falls it ignores motion for
about 2–3 s. Before a run, stay still and out of its view for 10 s.

**HW-PIR-1: hand-wave, poll mode**
`./build/crop_guard --mode=poll --poll-us=1000 --duration-s=60 --out=data/hw_pir_poll.csv`
Wave 3 times, 10–15 s apart.
Pass if: each wave produces one `motion_start` and then one `motion_end`; no
rows appear while idle; `latency_ns` is empty (unknown in poll mode by design);
`samples` ≈ 60 000; and `store_errors=0`.

**HW-PIR-2: hand-wave, irq mode**
The same with `--mode=irq --out=data/hw_pir_irq.csv`.
Pass if: the same rows appear, `latency_ns` is filled in, and `pir_edges` = 2 × waves.

**HW-PIR-3: clean shutdown**
Run without `--duration-s` and press Ctrl-C.
Pass if: the summary prints and the CSV ends with a complete row.

## HC-SR04 (distance)

Use a flat, hard target (a book or box) square to the sensor, with nothing
else within about 30° of its axis. Measure from the sensor's front face.

**HW-RNG-1: accuracy at known distances, both modes.** For D in 10, 30, 50 and 100 cm:
`./build/crop_guard --mode=irq --range-ms=100 --duration-s=5 --quiet --out=data/hw_rng_irq_D.csv`
Then run the same with `--mode=poll`.
Pass if: the mean of the `echo_ok=1` rows is within ±1 cm or ±3 % of D,
whichever is larger.
Also record the standard deviation and the number of `echo_ok=0` rows.

**HW-RNG-2: no target.** Point the sensor at open space (more than 4 m).
Pass if: the rows have `echo_ok=0`, either as timeouts (empty distance) or as
the clone's ~410 cm "no echo" pulse.

## Integrated system

**HW-PIR-0: is the PIR alive?** `gpiomon -c gpiochip0 26` while waving (Ctrl-C to stop).
Pass if: rising and falling edges are printed. If none appear, check the PIR's
power (5 V), its ground, and that OUT goes to GPIO26 (physical pin 37).

**HW-INT-1: walk-up threat, both modes.**
`./build/crop_guard --mode=irq --duration-s=60 --out=data/hw_int_irq.csv`
Stay still for 10 s. Then wave from more than 2.5 m away, wait 15 s, and wave
about 50 cm in front of the sensors. Repeat with `--mode=poll`.
Pass if: there are no `distance` rows while idle; `distance` rows appear only
between `motion_start` and `motion_end`; the far wave gives no `threat` (or
only once you come closer); the near wave gives exactly one `threat`, whose
distance is about 50 cm; and `store_errors=0`.

## Interrupt vs. polling benchmark

**HW-BENCH-0: loopback.** Fit a jumper from GPIO5 (pin 29) to GPIO6 (pin 31).
`tools/bench.sh` checks it before running (GPIO6 must follow GPIO5 = 1, 0, 1, 0).

**HW-BENCH-1: full run.** `make bench`. Keep the Pi otherwise idle (no desktop
apps or builds running).
Pass if: every configuration has `missed=0` and `spurious=0`, and
`results/summary.csv` and the histograms exist. Commit `results/`.

**HW-RNG-3: ECHO voltage.** Measure GPIO24 while ECHO is high (see `docs/wiring.md`).
Pass if: it reads ≤ 3.3 V.

## Camera (Phase 7, standalone)

Needs the OV5647 on the CSI connector. Power the Pi off before touching the ribbon cable.
Recordings go to `data/video/`. Details: `docs/camera.md`.

**HW-CAM-0: OS detection.** `rpicam-hello --list-cameras`
Pass if: it lists `0 : ov5647 [2592x1944 ...]`.

**HW-CAM-1: check.** `./build/crop_cam --check`
Pass if: it prints `camera available: 0 : ov5647 ...` and exits with 0.

**HW-CAM-2: one recording.** `./build/crop_cam --record --duration-s=5 --mkdir --verify`
Pass if: it saves `data/video/cam_*.h264` with about 150 frames (30 fps × 5 s) and leaves no `.part`
file. Also play the file (`ffplay` or VLC) and confirm the picture.

**HW-CAM-3: repeated recordings.** `./build/crop_cam --record --duration-s=5 --repeat=10 --verify`,
then `pgrep rpicam-vid`.
Pass if: there are 10 distinct files, each with about 150 frames, it reports `10 recording(s) ok, 0 failed`,
and no rpicam-vid process is left.

**HW-CAM-4: Ctrl-C.** Start `--record --duration-s=20` and press Ctrl-C after about 5 s.
Pass if: it exits 13 (interrupted), no rpicam-vid process is left, and the `.part` file decodes
with `ffprobe` (about 5 s of frames).

**HW-CAM-5: fault reporting.** Each of these must print its specific reason and exit non-zero:

| Fault | Command | Expected exit |
|---|---|---|
| Camera index absent | `--check --camera=1` | 3 |
| Query utility missing | `--check --probe-bin=/nonexistent/rpicam-hello` | 2 |
| Recorder missing | `--record --vid-bin=/nonexistent/rpicam-vid --duration-s=1` | 2 |
| Directory missing | `--record --dir=/nonexistent/video --duration-s=1` | 5 |
| Directory read-only | `--record --dir=<a chmod 555 dir> --duration-s=1` | 6 |

## Frame extraction (Phase 8, slice 1)

These run real FFmpeg on recordings from `crop_cam`. Frames go to `data/frames/` (see `docs/frames.md`).

**HW-FRM-1: valid recording.** `./build/crop_frames data/video/<5 s recording>.h264`
Pass if: about 5 frames; each file starts `P6\n640 480\n255\n`; no `.part` directory is left.
Also open one frame with an image viewer (or use `--format=jpg`).

**HW-FRM-2: very short recording.** `./build/crop_cam --record --duration-s=1`, then
`crop_frames` on it at the default interval and with `--interval-ms=200`.
Pass if: at least 1 frame at 1000 ms, and more at 200 ms (consistent with `ffprobe`'s frame count).

**HW-FRM-3 to HW-FRM-7: faults.** Each must print its specific reason and exit non-zero:

| Test | Input | Expected exit |
|---|---|---|
| HW-FRM-3 | nonexistent video | 2 |
| HW-FRM-4 | 0-byte file / text file named `.h264` | 3 / 9 (ffmpeg's error) |
| HW-FRM-5 | `--dir=/proc/frames` / a chmod 555 directory | 6 / 7 |
| HW-FRM-7 | `--ffmpeg-bin=/nonexistent/ffmpeg` | 5 |

**HW-FRM-6: no overwriting.** Record `sha256sum` of several videos. Run `crop_frames` on all of them,
then save `stat -c '%n %s %Y'` of every frame. Run it again.
Pass if: there is a new run directory per video per run, the first run's frames are unchanged, and `sha256sum -c` passes.

## Visual features (Phase 8, slice 2)

`crop_features` on frames from `crop_frames` (see `docs/features.md`). These are measurements only;
no test may claim that a bird was "detected".

**HW-FX-1: several real frames.** `./build/crop_features --mask=otsu|sauvola data/frames/*/frame_*.ppm`
Pass if: one 41-column row per frame, status `ok`, every fraction in [0, 1], exit 0. Record ms/frame.

**HW-FX-2: empty scene vs. bird (fixed camera, do not move it between recordings).**
1. `crop_cam --record --duration-s=10` of the empty scene; `crop_frames --interval-ms=500` on it.
2. Same scene with a bird (or a bird photo held up; label it **proxy** in RESULTS.md); extract its frames.
3. Run all three masks; for KNN use `--bg-dir=<empty run>` and hold 1–2 empty frames *out* of that directory.
Record: n_regions, r1_area, compactness for bird frames vs. held-out empty frames. This is an observation.

**HW-FX-3: blank frames.** A frame recorded with the lens covered, and a synthetic all-grey 640×480 PPM.
Pass if: `ok`, sd_y ≈ 0 for the grey image, 0 regions with Otsu and Sauvola on the grey image.

**HW-FX-4: invalid input.** Each must give a row with the error text and a non-zero exit, and the run continues:

| Input | Expected status / exit |
|---|---|
| text file named `.ppm` | not a binary PPM, 3 |
| truncated PPM (first 5000 B of a frame) | image data truncated, 5 |
| a JPG frame | not a binary PPM, 3 |
| missing path | image missing or unreadable, 2 |

**HW-FX-5: memory.** `valgrind --leak-check=full --error-exitcode=1 ./build/crop_features <frames and invalid files>`
and `valgrind --leak-check=full --error-exitcode=1 ./build/tests/unit/test_imgfeat`.
Pass if: "All heap blocks were freed" and exit status not 1.

## Feature evaluation (Phase 8, slice 3)

`crop_feval` on `crop_features` CSVs and a hand-written labels file (see `docs/feval.md`).
The output measures separation; it is not detection accuracy for a deployed system.

**HW-FE-1: labelled runs (fixed camera, one session).**
1. Record and extract (`crop_frames --interval-ms=500`, plus `--format=jpg` for viewing) these runs:
   - 1 empty run used **only** as the KNN background
   - at least 3 empty runs
   - at least 3 bird runs (real or proxy), with the bird at different positions and distances
2. Write `labels.csv`: one `<run dir>/,none|bird` line per run. After viewing the JPGs, add frame lines (`skip`, or `none` where the bird is out of view). Do not label the background run.
3. Run `crop_features` with `--bg-dir=<bg run>`, `--mask=otsu` and `--mask=sauvola` on the labelled runs, then `crop_feval --labels=labels.csv` on each CSV.

Record: the top features by `bacc_loro` (not by AUC) for each mask, `folds_used`, and whether the birds were real or proxy.

**HW-FE-2: error handling.** Each must name the file and line (or the file) and exit with the code shown:

| Input | Expected exit |
|---|---|
| a label other than bird, none or skip | 3 |
| a features row with the wrong number of fields | 3 |
| a `--regions` CSV | 3 |
| a missing file | 2 |

Also run valgrind as in HW-FX-5.

## Integrated system (integration slice 1)

`crop_guard --investigate` (see `docs/integration.md`). Use `--out=` and `--inv-out=` to keep each test's files apart.

**HW-INV-1: PIR check.** `./build/crop_guard --duration-s=20 --range=off --out=<f>` while waving in front of the PIR.
Pass if: `motion_start`/`motion_end` rows appear. The last PIR entry in RESULTS is user-reported only.

**HW-INV-2: worker alone.** `./build/crop_investigate` with the empty scene, then with the (proxy) bird.
Record: the verdict, `fg_frac` per frame, and the stage times (record, frames, verdict).

**HW-INV-3: integrated scenarios** (`./build/crop_guard --investigate --duration-s=120 ...`):

| Scenario | Expect |
|---|---|
| Walk in, place the proxy bird within 200 cm of the HC-SR04, step back | 1 investigation; verdict recorded |
| Motion only beyond 200 cm (no object near) | `distance` rows, no investigation |
| A second approach within `--cooldown-s` | no second investigation |
| Hand or other object close, no bird | 1 investigation; record the verdict honestly (a false positive is expected) |

**HW-INV-4: faults.**
- `--worker=/nonexistent`, then trigger: `spawn_error` row.
- Ctrl-C during an investigation: `interrupted` row, and `pgrep -a 'rpicam|ffmpeg|crop_investigate'` empty afterwards.

**HW-INV-5: latency.** For each investigation, look at `spawn_latency_ms`, the worker log's recording start, and the clip's first frame.

## Storage and logging (slice 2)

See `docs/logging.md`. Use a fresh `--log=`, `--out=` and `--inv-out=` per test, unless the test is about continuing a file. Old slice-1 results files are refused; that is expected.

**HW-LOG-1: normal run.** `./build/crop_guard --investigate --min-cm=15 --alert-cm=24 --heartbeat-s=60 --duration-s=180 --out=<ev> --inv-out=<inv> --log=<log>`, with one investigation (print in place, wave from the side).
Pass if `<log>` has `startup`, one `investigation event_id=1 ... classification=... video=...`, ≥ 2 `heartbeat` and `shutdown reason=duration`, and `<inv>` row 1 has event_id 1.

**HW-LOG-2: restart continues.** Repeat HW-LOG-1 with the same three files.
Pass if the new `startup` shows the previous totals, the new investigation has `event_id=2`, and the heartbeat totals include both runs.

**HW-LOG-3: ultrasonic failure and recovery.** `--range=always --fault-echoes=10 --heartbeat-s=60`. After about 10 s, unplug the HC-SR04's ECHO wire (at the divider) for about 10 s, then reconnect it.
Pass if there is exactly one `sensor_fault sensor=hcsr04` and then one `sensor_recovered sensor=hcsr04 down_s≈…`.

**HW-LOG-4: camera failure.** `--investigate --worker=/nonexistent --cooldown-s=5`, then trigger twice.
Pass if there are two `investigation ... status=spawn_error` lines and one `sensor_fault sensor=camera`. Then Ctrl-C should give `shutdown reason=signal`.

**HW-LOG-5: hourly heartbeat.** Default options, idle, for more than 1 h.
Pass if there is one heartbeat about 3600 s after `startup`.

## Supervision and fault recovery (slice 3)

See `docs/supervision.md`. These tests use the default `--arch=multi`. Use fresh `--log=`, `--out=`, `--inv-out=` and `--resources=` files per test. Run `tools/inject.sh` from a second terminal while crop_guard runs.

**HW-SUP-1: sensor process killed.** `./build/crop_guard --range=always --duration-s=60 --heartbeat-s=20 --resource-s=10 --out=<ev> --log=<log> --resources=<res>`; at about 20 s run `tools/inject.sh pir`, and at about 40 s `tools/inject.sh hcsr04`.
Pass if, for each kill, `<log>` shows `process_exit ... reason=signal:9` → `degraded mode=distance_only` (pir) or `mode=motion_only` (hcsr04) → `process_up ... restarts=1` → `restored mode=both`, all within about 2 s. Distance rows must continue in `<ev>` during the PIR outage, and `<res>` must show the new pid after each restart.

**HW-SUP-2: HC-SR04 unplugged.** `./build/crop_guard --investigate --min-cm=15 --alert-cm=24 --range=always --fault-echoes=10 --duration-s=120 ...`. After about 20 s, unplug the HC-SR04 ECHO wire (at the divider). Wave at the PIR, wait out the cooldown, then reconnect the wire.
Pass if the log shows `sensor_fault sensor=hcsr04` → `degraded mode=motion_only pir=up hcsr04=fault`, then an `investigation ... trigger=motion_only distance_cm=none` for the wave, then `sensor_recovered sensor=hcsr04` → `restored mode=both`. No `process_exit` should appear: the process stays up.

**HW-SUP-3: soak with injected faults (≥ 1 h).** `./build/crop_guard --investigate --min-cm=15 --alert-cm=24 --heartbeat-s=600 --resource-s=60 --out=<ev> --inv-out=<inv> --log=<log> --resources=<res>`, print in place.
- At about 10 min: `tools/inject.sh pir`.
- At about 25 min: `tools/inject.sh hcsr04`.
- At about 40 min: unplug the ECHO wire for about 2 min (wave once while it is unplugged).
- Trigger one investigation before the first fault and one after the last recovery. Stop with Ctrl-C after at least 60 min.

Pass if:
- every fault shows detection → degraded → restart or recovery → restored;
- both investigations are `ok`;
- `shutdown reason=signal` is logged;
- `<res>` RSS does not grow over the hour (record first, last and max per process);
- CPU per process is recorded.

**HW-SUP-4: single-process path unchanged.** `COUNT=200 IDLE_S=5 CONFIGS="irq poll:1000" tools/bench.sh` (needs the GPIO5→GPIO6 jumper; `bench.sh` now passes `--arch=single`).
Pass if the latency and CPU are in line with the earlier benchmark results in this file.

## Soak preparation and the 48-hour run (slice 4)

See `docs/soak.md`. Runs are systemd user units, started with `tools/soak.sh`. Each run gets its own `data/soak/NAME/`. Record the preflight output and the full `check` output in `RESULTS.md`.

**HW-SOAK-0: 20-minute validation** (the brief says one hour; shortened to 20 minutes by the user). Print in place; HC-SR04 and PIR connected.
1. `tools/soak.sh preflight`. It must end with `preflight: PASS`. Note the Wi-Fi state it prints.
2. `tools/soak.sh start val20 --heartbeat-s=120`.
3. About 2 min in: wave once (investigation before the faults). `tools/soak.sh status val20` should show rows and a heartbeat.
4. About 5 min: `tools/soak.sh inject val20 pir`. About 8 min: `tools/soak.sh inject val20 hcsr04`.
5. About 11 min: unplug the HC-SR04 ECHO wire (at the divider). Wave while it is unplugged (a `trigger=motion_only` investigation is expected). Reconnect after about 60 s, then wave once more so ranging can show the recovery.
6. About 16 min: wave once after the cooldown (investigation after the faults).
7. At 20 min or later: `tools/soak.sh stop val20`, then `tools/soak.sh check val20 --min-duration-s=1200`.

Pass if `check` prints `result: PASS`. That means:
- duration ≥ 1200 s;
- the shutdown line is the last line;
- events are stored with 0 store errors;
- heartbeats are about every 120 s;
- resources rows exist for crop_guard, pir and hcsr04;
- the faults line shows 2 process_exit / 2 back up and ≥ 1 hcsr04 sensor_fault / recovered;
- the storage projection is within limits.

Also note `du -sh data/soak/val20 data/video` before and after. Only after HW-SOAK-0 passes, start HW-SOAK-48.

**HW-SOAK-48: official 48-hour run.** The graded log must show a timestamped startup, a heartbeat at least hourly with process liveness, RSS and cumulative counts, at least one injected fault (a sensor unplugged for 10 minutes, or `kill -9` of a sensor process) with detection, degradation and recovery, and an orderly end.

1. Do not run `make` or reboot during the run (a rebuilt binary would be used by the next sensor restart). Keep the Pi on mains power.
2. `tools/soak.sh preflight` (must PASS), then `tools/soak.sh start soak48 --duration-s=176400 --heartbeat-s=1800`: 49 h (a margin over 48 h), a heartbeat every 30 min, resources every 60 s.
3. Injected faults, with their times written down:
   - `tools/soak.sh inject soak48 pir`, and later `tools/soak.sh inject soak48 hcsr04` (`kill -9`; detected without any motion): expect `process_exit … signal:9` → `degraded` → `process_up` → `restored`.
   - **Unplug the HC-SR04 ECHO wire for 10 minutes.** Ranging only runs during PIR motion, so wave at the PIR right after unplugging (expect `sensor_fault sensor=hcsr04 reason=no_echo` → `degraded mode=motion_only`), and again right after plugging it back in (expect `sensor_recovered down_s≈600` → `restored`). Without the waves, nothing is detected or recovered.
4. `tools/soak.sh status soak48` occasionally; do not stop it. It ends by itself with `shutdown reason=duration`.
5. `tools/soak.sh check soak48 --min-duration-s=172800`, then `tools/soak.sh evidence soak48 --min-duration-s=172800`. Keep `data/soak/soak48/` (system.log is the deliverable; evidence.txt is the extract).

