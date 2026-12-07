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
