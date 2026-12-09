# CS370-Term-Project

Crop-Guardians: a Raspberry Pi 3B device that detects potential crop threats
with a PIR motion sensor and an HC-SR04 distance sensor (see `problemMemo.md`).
The core is C17 and uses libgpiod v2.

| Document | Content |
|---|---|
| `docs/milestone1.md` | Milestone 1 requirements → where each is met, with evidence; known gaps |
| `docs/camera.md` | Standalone camera capture (`crop_cam`): rpicam-vid child process, duration control, error codes |
| `docs/frames.md` | Frame extraction from recordings (`crop_frames`): ffmpeg child process, sampling, PPM output, error codes |
| `docs/logging.md` | Storage and logging: event ids, system log (`data/system.log`: startup, heartbeat, investigations, sensor faults/recoveries, errors, shutdown), cumulative counts |
| `docs/integration.md` | Integrated system (`crop_guard --investigate`): PIR + HC-SR04 decision, camera capture and provisional rule in a child process, unified results CSV |
| `docs/feval.md` | Feature evaluation against hand labels (`crop_feval`): AUC, thresholds, leave-one-run-out; labels file format |
| `docs/features.md` | Visual features of frames (`crop_features`): brightness, colour, edges, Otsu/Sauvola/KNN masks, region shape; limits of each |
| `docs/wiring.md` | Pins (BCM and physical), the ECHO voltage divider, the input pull-down |
| `results/README.md` | Interrupt vs. polling results and interpretation |
| `tests/hw/README.md`, `tests/hw/RESULTS.md` | Physical test procedures and the dated log of every hardware run |
| `transcripts/README.md` | Raw Claude Code session transcripts |
## Hardware setup
```sh
required parts:
   Raspberry pi 3B
   jumper wires (male to female, female to female, male to female)
   breadboard
   2.2 ohm resistors
   1 ohm resistor
   Arducam 5MP
   HC-SR04 sensor (motion sensor)
   HC-SR501 (PIR)
   recommended 32GB micro SD card
   Micro USB power supply

How to wire:
   HC-SR04:
      GND to any GND or pin 2 or 4
      TRIG to pin 16
      ECHO to breadboard to 1 ohm resistor to 2.2 ohm resistor to pin 18
   PIR/HC-SR501:
      VCC to 2 or 4
      GND to any GND
      OUT to 37

   !depending on the quality of the PIR, the wifi signal from the pi could interfere with PIR sensing, so position it as far from the pis board as your jmper wires allow!

   Arducam:
      connect ribbon cable to CSI camera port

Required OS on the pi3B:
   Raspberry PI OS 64-bit Trixie
      
      
      
      
      
   
```
## Build

```sh
sudo apt install libgpiod-dev   # one-time
make                            # builds build/crop_guard, crop_cam, crop_frames, crop_features, crop_feval, crop_investigate (-Wall -Wextra -Werror)
make check-flags                # clean rebuild + all tests
```

## Run

```sh
./build/crop_guard                          # integrated system, interrupt-driven; Ctrl-C to stop
./build/crop_guard --mode=poll --poll-us=1000
./build/crop_guard --alert-cm=150 --range-ms=200
./build/crop_guard --range=always           # range continuously (testing/benchmarks)
./build/crop_guard --range=off              # PIR only
./build/crop_cam --check                    # camera (standalone, see docs/camera.md)
./build/crop_frames data/video/<file>.h264  # frames from a recording (see docs/frames.md)
./build/crop_features data/frames/<run>/frame_*.ppm  # feature CSV per frame (see docs/features.md)
./build/crop_guard --investigate          # sensors decide, camera + rule investigate (docs/integration.md)
cat data/system.log                         # startup/heartbeat/investigation/fault/shutdown lines (docs/logging.md)
tools/inject.sh pir                         # fault injection: kill the PIR process (docs/supervision.md)
cat data/resources.csv                      # RSS/CPU per process every --resource-s (default 60)
./build/crop_guard --arch=single            # one process, as before (the benchmark uses it)
tools/soak.sh preflight                     # soak runs as systemd user units (docs/soak.md)
tools/soak.sh start val20 --heartbeat-s=120 # ... status / inject / stop / check / evidence val20
./build/crop_feval --labels=labels.csv features.csv  # how well each feature separates labelled frames (docs/feval.md)
./build/crop_cam --record --duration-s=5 --mkdir --verify
./build/crop_guard --duration-s=60 --out=data/run.csv --quiet
./build/crop_guard --probe                  # hardware access check only
./build/crop_guard --help                   # all options
```

By default (`--arch=multi`) each sensor runs in its own process (`crop_sensor`),
supervised by `crop_guard`: if one exits or hangs, it is logged, the system
continues with the other sensor (degraded mode), and the process is restarted
with backoff. See `docs/supervision.md`.

How the sensors work together (default `--range=motion`):

1. The **PIR** reports `motion_start` and `motion_end`. The HC-SR04 stays idle while nothing moves.
2. On `motion_start` the **HC-SR04** pings right away, then every `--range-ms`
   (default 100, minimum 60) until `motion_end`. A new episode still waits at
   least 60 ms after the previous ping, and the first ping waits 60 ms after startup.
3. The first in-range reading closer than `--alert-cm` (default 200; 0 = off)
   during an episode stores one **`threat`** event: motion and proximity together.

Events are appended to `data/events.csv` by default:

| Column        | Meaning |
|---------------|---------|
| `t_mono_ns`   | CLOCK_MONOTONIC edge time: the kernel timestamp (irq) or the sample that saw the change (poll). For distance rows this is the ECHO falling edge, or the time a timeout was detected |
| `t_wall_iso`  | UTC time the event was handled |
| `mode`        | `irq` or `poll` |
| `event`       | `motion_start`, `motion_end`, `distance`, `threat` |
| `distance_cm` | distance and threat rows; empty when the echo timed out |
| `echo_ok`     | distance and threat rows; 1 if the reading is in the 2–400 cm range |
| `latency_ns`  | edge-to-handler time, irq mode only. Empty in poll mode, where the true edge time is unknown |

In poll mode, ranging busy-reads ECHO from the trigger until the echo ends.
PIR sampling pauses for that time, which is the cost of polling that the irq
mode avoids.

## Interrupt vs. polling benchmark

```sh
make bench        # about 5 minutes; needs a jumper from GPIO5 (pin 29) to GPIO6 (pin 31)
COUNT=200 IDLE_S=5 CONFIGS="irq poll:1000" tools/bench.sh   # quick run
```

The receiver is the unchanged pipeline (`crop_guard --pir-pin=6 --range=off`),
so every edge goes through the production path: irq or poll → PIR state
machine → CSV with fsync. A separate process, `tools/stimulus`, toggles GPIO5
at random 20–50 ms intervals and logs CLOCK_MONOTONIC just before each write.
`tools/analyze` pairs each stimulus edge with its stored row and computes
**latency = handler time − stimulus time**. Handler time is the kernel edge
timestamp + `latency_ns` (irq), or the time of the sample that saw the change (poll).

Each configuration (irq; poll at 100 µs, 1 ms, 10 ms) also runs idle to
measure CPU at rest. CPU comes from `getrusage` over the pipeline run. Output
goes to `results/`:

| File | Content |
|------|---------|
| `summary.csv` | per configuration: edges, matched/missed/spurious, latency min/p50/p90/p99/max/mean (µs), CPU % under load and idle |
| `latency_<label>.csv` | every edge; for irq, also split into stimulus→kernel timestamp and kernel→handler |
| `hist_<label>.csv` | latency histogram (40 bins; the last is overflow) |
| `env.txt`, `raw/` | platform, CPU governor and git revision; raw stimulus logs, event CSVs and receiver logs |

Known bias: the stimulus time is taken just *before* the GPIO write (about
6 µs on average), so every latency is overstated by at most the write time,
equally in all modes.

## Tests

| Target           | Kind          | Hardware needed |
|------------------|---------------|-----------------|
| `make test-unit` | software-only | no              |
| `make test-mock` | mocked HW     | no              |
| `tests/hw/`      | physical HW   | yes (manual; log in `tests/hw/RESULTS.md`) |

## Transcripts

```sh
make transcripts   # copy this project's raw session .jsonl files into transcripts/, with checksums
```

Run it after a session's last message (an open session's file keeps growing), then commit.
