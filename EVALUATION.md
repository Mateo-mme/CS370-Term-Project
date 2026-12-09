# EVALUATION - Crop Guardians

Mateo Estrada, Juan Gutierrez 

**Hardware and builds** Everything was measured on a Raspberry Pi 3 Model B, with a HC-SR501 PIR on GPIO26, an HC-SR04 with a voltage divider
on GPIO23/24, and an ov5647 camera.

| Run | Date | What | Build | Raw files |
|---|---|---|---|---|
| `make bench` | Oct 28 | interrupt vs. polling (Mechanism B) | Phase 5  | `results/` |
| HW-INV / HW-FE runs | Dec 6–7 | camera, features, investigations | per `tests/hw/RESULTS.md` | `tests/hw/RESULTS.md` |
| `val20b` | Dec 7, 20 min | fault-injection validation | `main` | `soak/val20b/` |
| `soak48` | Dec 7–9, 49 h | the graded soak | `main` | `soak/soak48/` |

## 1. Latency
**GPIO input path (Mechanism B benckmark, idle CPU).** 'tools/stimulus' toggles GPIO5, jumpered to GPIO6, which the unchanged 'crop-guard' recieves. 1000 edges per configuration, random 20-50ms spacing. Latency = handler time muns the time just before the stimulus write. Source: 'results/summary.csv', with the full distributions in 'results/hist_*.csv'.

| Mechanism | p50 | p90 | p99 | max | missed |
|---|---:|---:|---:|---:|---:|
| irq (edge events) | 83 µs | 129 µs | 3.86 ms | 34.7 ms | 0 / 1000 |
| poll 100 µs | 68 µs | 106 µs | 140 µs | 27.8 ms | 0 / 1000 |
| poll 1 ms | 538 µs | 944 µs | 13.2 ms | 35.7 ms | 0 / 1000 |
| poll 10 ms | 4.86 ms | 9.00 ms | 9.99 ms | 25.1 ms | 2 / 1000 |

The tens-of-ms tails appear in every, mode and they come from the pre-row 'fsync' in the same event loop (SD card fsync: p50 3.8ms, p99. 10.8ms, max 22ms; 'resutls/README.md'), not from the input machine.

**Under loaded CPU: not measured.** Every latency above was measured with the CPU
otherwise idle (load average 0.17, `results/env.txt`). We did not repeat the benchmark
with the CPU under contention (for example `stress-ng --cpu 4`), so we can't say how much
the p99 and max values grow under load. The `load_cpu_pct` column in
`results/summary.csv` is not that measurement: it is the CPU cost of handling the 1000
events (section 5), not event latency while other work competes for the CPU. See
Limitations.

**Event to investigat.** From 'motion_start' to the investigation trigger, and from trigger to worker spawn:

| Source | motion → trigger | trigger → spawn | whole investigation |
|---|---:|---:|---:|
| HW-INV-3 A/C, 4th runs | 108–109 ms | 8.7 ms | 8.6 s |
| `soak48` investigation 1 | 119.6 ms | 13.8 ms | 12.5 s |
| `soak48` investigation 2 | 123.9 ms | 13.5 ms | 8.4 s |



# Evaluation - Crop-Guardians

Mateo Estrada, Juan Gutierrez. CS370 term project, December 2026.


## Setup

Everything was measured on one Raspberry Pi 3 Model B (kernel `6.18.x+rpt-rpi-v8`) in one indoor room. The PIR (HC-SR501) is on GPIO26, the HC-SR04 is on GPIO23/24 through a voltage divider, and the camera is an ov5647.

| Run | What it tested | Build | Raw files |
|---|---|---|---|
| `make bench` | interrupts vs. polling (Mechanism B) | Phase 5 | `results/` |
| HW-INV / HW-FE runs | camera, features, investigations | see `tests/hw/RESULTS.md` | `tests/hw/RESULTS.md` |
| `val20b` | fault injection | `main`| `soak/val20b/` |
| `soak48` | the graded soak | `main` | `soak/soak48/` |

## 1: Latency

### Method
`tools/stimulus` toggles GPIO5, which is jumpered to GPIO6. The normal `crop_guard` program receives the edge. We sent 1000 edges per setting, spaced randomly 20–50 ms apart. Latency is the time the handler ran minus the time just before the stimulus wrote the pin.

### Data (idle CPU)
Source: `results/summary.csv`. The full distributions are in `results/hist_*.csv`.

| Mechanism | p50 | p90 | p99 | max | missed |
|---|---:|---:|---:|---:|---:|
| irq (edge events) | 83 µs | 129 µs | 3.86 ms | 34.7 ms | 0 / 1000 |
| poll 100 µs | 68 µs | 106 µs | 140 µs | 27.8 ms | 0 / 1000 |
| poll 1 ms | 538 µs | 944 µs | 13.2 ms | 35.7 ms | 0 / 1000 |
| poll 10 ms | 4.86 ms | 9.00 ms | 9.99 ms | 25.1 ms | 2 / 1000 |

### Loaded CPU: not measured
All of these numbers were measured with the CPU otherwise idle (load average 0.17, `results/env.txt`). We did not rerun the benchmark while something else kept the CPU busy (for example `stress-ng --cpu 4`), so we can't say how much the slow tail grows under load. The `load_cpu_pct` column in `results/summary.csv` is something else: it is how much CPU our program used while handling the 1000 events (section 5).

### From motion to investigation (live system)

| Source | motion → trigger | trigger → worker starts | whole investigation |
|---|---:|---:|---:|
| HW-INV-3 A/C, 4th runs | 108–109 ms | 8.7 ms | 8.6 s |
| `soak48` investigation 1 | 119.6 ms | 13.8 ms | 12.5 s |
| `soak48` investigation 2 | 123.9 ms | 13.5 ms | 8.4 s |

### What it means
- The slow tail (tens of ms) shows up in every mode. It comes from saving each row to the SD card with `fsync` in the same loop (fsync p50 3.8 ms, p99 10.8 ms, max 22 ms; `results/README.md`), not from interrupts or polling.
- The trigger takes about 0.1 s because it waits for 2 close distance readings, 100 ms apart. M2's target was "90 % of captures begin within 1 s of the trigger". The trigger and worker start are well inside 1 s, but we never logged when the camera's first frame is actually captured. Camera startup is part of the 8–12 s total.
- In `soak48`, handling a PIR edge took 67 µs. The first edge after 31.5 idle hours took 4.4 ms. Distance readings took 23–67 µs (`soak/soak48/events.csv`).

## 2: Resource footprint over the 49-hour soak


### Data
Source: `soak/soak48/resources.csv` (one sample per process every 60 s, 2,939 samples each) and the heartbeats in `system.log`.

| Process | RSS min–max | RSS start → end | CPU average / max | Restarts |
|---|---|---|---|---:|
| crop_guard (supervisor, storage, decisions) | 1480–1632 kB | 1632 → 1592 kB | 0.07 % / 0.10 % | — |
| pir sensor process | 1368–1508 kB | 1508 → 1436 kB | 0.04 % / 0.07 % | 0 |
| hcsr04 sensor process | 1368–1508 kB | 1508 → 1456 kB | 0.37 % / 0.48 % | 0 |
| investigation worker (2 runs) | peak 7772 kB | — | — | — |

### What it means
- **No memory growth.** Every process ended at or below the RSS it started with. The whole system uses about 4.5 MiB at rest.
- The hcsr04 process uses the most CPU (0.27–0.41 %), switching between two levels. `crop_guard` and `pir` stay under 0.1 %.
- The disk went from 20,686 to 20,381 MB free in 49 h, with 0 storage errors.
- There were 98 heartbeats, one every 1800.0 s (gaps 1799.9–1800.1 s).

## 3: Domain metric - is it a bird?

Our product comes down to one question: when something comes close, is it a bird? For ground truth we used what the frames actually showed. A person looked at every frame, as recorded in `tests/hw/RESULTS.md`. Every "bird" is a **printed photo of a bird** (a proxy). We had no real bird to test with.

### Live investigations, one verdict per clip
The rule we shipped: a clip is a bird if at least half of its 6 frames have Sauvola fg_frac ≥ 0.04.

| Run (RESULTS.md / log) | What was in front of the camera | Verdict | Correct? |
|---|---|---|---|
| HW-INV-2 | catbird print | bird | yes |
| HW-INV-3 A (×2) | print | bird, bird | yes, yes |
| HW-INV-3 C #1 | wall; the print only in the last frame | no_bird | **no (missed a late arrival)** |
| HW-INV-3 C #2 | print | bird | yes |
| HW-INV-3 D (×2) | empty wall | no_bird, no_bird | yes, yes |
| HW-INV-3 D rerun (×2) | hand in frames 2–5; empty wall | no_bird, no_bird | yes, yes |
| HW-INV-3 A 4th | print | bird | yes |
| HW-INV-3 B 4th | wall and desk (an arm was in the sonar beam) | no_bird | yes |
| HW-INV-3 C 4th | print | bird | yes |
| HW-INV-3 D 4th | **hand only, 16–17 cm away** | bird | **no (false positive)** |
| `val20b` (×3) | print | bird ×3 | yes ×3 |

We left out the first HW-INV-3 B run, because its first frame shows a blurry red object we can't identify.

| | said bird | said no_bird |
|---|---:|---:|
| **really a bird (print)** | 9 | 1 |
| **really not a bird** | 1 | 5 |

### Result
**Accuracy 14/16 = 87.5 %. Precision 9/10. Recall 9/10.** This is 16 clips from one scene.

### What it means
- This does **not** meet M2's target of at least 80 % on held-out data of real species. Our data are printed photos, there are only a few clips, and nothing was held out.
- The two mistakes are exactly the two weaknesses that led to the new classifier (section 6): a hand passes a plain foreground threshold, and a bird that shows up late fails the 50 % rule.
- **Frame level (HW-FE-1, `data/features/hwfe1_20261207/`):** 105 labelled frames (63 print, 42 empty) from 5 runs. Sauvola fg_frac separates them perfectly (AUC 1.0, leave-one-run-out balanced accuracy 1.0). But every positive is a large flat print, and frames from the same run look almost identical, so this is really only 5 independent samples.

## 4: Fault injection

### Method
We injected faults in run `val20b`. Raw log: `soak/val20b/system.log`.

### Data

| Failure | What we did | How it was detected (log line) | Kept running as | Recovery |
|---|---|---|---|---|
| Sensor process dies | `tools/soak.sh inject val20b pir` (SIGKILL), 17:48:48.997Z | `process_exit name=pir reason=signal:9` | `distance_only` | new pid 30048, `restored mode=both` after **1.06 s** |
| Sensor process dies | `inject val20b hcsr04` (SIGKILL), 17:51:47.624Z | `process_exit name=hcsr04 reason=signal:9` | `motion_only` | new pid 30408, restored after **1.11 s** |
| HC-SR04 gets no echo (ECHO wire pulled) | first timeout at 17:55:08.000Z | `sensor_fault sensor=hcsr04 reason=no_echo readings=10`, 0.9 s later | `motion_only`; an investigation still ran at 17:55:58 | `sensor_recovered down_s=59.8`, restored |

The run ended cleanly (`shutdown … faults=none`), with 0 storage errors and the 13 timeouts from the unplug all recorded.

## 5: Mechanism comparisons

### B: interrupts vs. polling

**Method.** The loopback benchmark from section 1, plus `getrusage` CPU time over each run (a 30 s idle run with no events, and the 1000-edge run).

**Data** (`results/summary.csv`; each value is user+sys CPU time divided by wall time):

| Mechanism | CPU idle (no events) | CPU while handling 1000 events | missed edges |
|---|---:|---:|---:|
| irq | 0.050 % | 1.065 % | 0 / 1000 |
| poll 100 µs | 12.925 % | 12.308 % | 0 / 1000 |
| poll 1 ms | 2.099 % | 2.626 % | 0 / 1000 |
| poll 10 ms | 0.389 % | 1.235 % | 2 / 1000 |

The "handling events" column includes saving each event to the CSV with fsync, so it's the cost of the whole pipeline, not only the input method.

**Conclusion.** To get latency as low as interrupts, polling has to check every 100 µs, which uses about 260 times more CPU while idle. Interrupts also can't miss a short pulse, because the kernel queues each edge with its timestamp; polling at 10 ms missed 2. For a field device on battery or solar power, interrupts are the right choice.

### E: multiple processes with a supervisor

**Method.** Kill each sensor process with SIGKILL during a live run (section 4), and track the memory of each process over 49 h (section 2).

**Data.** Every kill was detected. The system kept working with the other sensor, and the killed process was back in 1.06–1.11 s. The cost is three processes of about 1.4–1.6 MiB each (about 4.5 MiB in total), with no growth over 49 h.

**Conclusion.** The isolation works: one sensor dying no longer takes down the whole system, as it would with one process. **Not measured:** whether moving storage out of the sensor processes removes the fsync slow tail from section 1. We planned an `--arch=single` vs. `--arch=multi` benchmark (HW-SUP-4) but never ran it.

## 6: New classifier after the freeze (branch `juan/classifier`)

The two mistakes in section 3 led Juan to build a new classifier. It was written after the feature freeze, so it was never soaked and isn't in the build we demo. The code is in `src/classify.c` on the `juan/classifier` branch.

- **Checks on each frame:** fg_frac, then the largest region's fill, aspect ratio and skin fraction (hue **and** saturation, so a red cardinal isn't mistaken for skin), then its real size from the HC-SR04 distance, or its share of the frame when there is no distance.
- **Rule for the clip:** k passing frames in a row, or k_end passing frames at the end of the clip, so a late arrival still counts.
- **Testing:** unit-tested, including with the real per-frame values from HW-INV-3 D. Those tests show that even the strictest clip rule calls the 4th-run hand a bird, so fg_frac alone can never reject a hand; the shape, skin and size checks have to do it. A test proves its default settings give exactly the same verdicts as the shipped rule.
- **Not done:** every other threshold is left open and **not calibrated**. We didn't have labelled clips in time to set them.

## 7: Limitations

- **No real birds.** Every positive is a printed photo, in one room and one scene. We make no accuracy claim for real birds or outdoor scenes (M2 promised species classification at ≥ 80 %).
- **The shipped classifier is a single foreground threshold.** It calls a hand, and any dark object near the camera (for example a fox print), a bird.
- **Known bug in the soaked build.** Three lines in `src/pipeline.c` read `edge_ns` in the same function call that sets it, and C doesn't define that order. On a lab PC, gcc gave garbage timestamps. The Pi's compiler happened to get it right (the soak's timestamps and latencies look correct). The fix is on `juan/classifier` (`8925b4d`), not in the frozen build.
- **Latency was only measured on an idle CPU.** The spec asks for latency distributions on both an idle and a loaded CPU, and we only have the idle half. The `load_cpu_pct` values are the CPU cost of handling events, not latency when other work competes for the CPU. We'd expect a busy CPU to widen the slow tail, especially for interrupts, which depend on the scheduler waking the process up, but we didn't measure it. The benchmark is also a single run on the `ondemand` CPU governor.
- **Camera timing.** A "1 s" recording held only about 0.7 s of video (21 frames). A full investigation takes 8–14 s, mostly camera startup and software video decoding on the Pi 3B.
- **PIR false triggers.** The PIR fired every 5–6 s with nobody in view until we replaced the module and wires. We never confirmed the real cause.
- **`test_feval` fails** its memory-statistics check with gcc (4576 → 4816 bytes in use). It fails the same way on `main`, and valgrind finds no leak, so we accepted it as a known baseline.
- **Everything is from one Pi 3B.** We haven't tested a our original idea of using a Pi 5. It has no hardware H.264 video encoder, and its GPIO goes through a separate chip (RP1), so the benchmark would need to be rerun there.

