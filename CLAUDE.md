# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project

CS370 Term Project (Crop-Guardians): a PIR + HC-SR04 crop-threat monitor on a Raspberry Pi 3B. The core is C17, built with `-Wall -Wextra -Werror` and libgpiod v2. Raw Claude Code `.jsonl` transcripts must be preserved for submissions; never modify or delete them.

## Commands

- Build: `make` → `build/crop_guard`
- Clean rebuild + all tests: `make check-flags`
- Software-only tests: `make test-unit`; mocked-hardware tests: `make test-mock`
- Single test: `make build/tests/unit/test_pir && ./build/tests/unit/test_pir`
- UBSan run: `make BUILD=/tmp/san CFLAGS="-O1 -g -fsanitize=undefined -fno-sanitize-recover=all" test` (ASan does not work on this Pi's 39-bit VA kernel)
- Interrupt vs. polling benchmark: `make bench` (needs the GPIO5→GPIO6 jumper; `tools/bench.sh` refuses to run without it). Quick run: `COUNT=200 IDLE_S=5 CONFIGS="irq poll:1000" tools/bench.sh`
- Preserve transcripts: `make transcripts` (byte-for-byte copy into `transcripts/` + `SHA256SUMS`; run after the session's last message)
- Hardware access check: `./build/crop_guard --probe` (add `--mode=poll` for polling)
- Camera (standalone): `./build/crop_cam --check`; `./build/crop_cam --record --duration-s=5 --mkdir --verify` (videos in `data/video/`)
- Frames from a recording: `./build/crop_frames data/video/<file>.h264` (PPM, 1 frame/s, 640 px wide → `data/frames/<stem>_<time>_<seq>/`)
- Features of frames: `./build/crop_features [--mask=otsu|sauvola] [--bg-dir=<empty-scene run> (KNN)] [--regions] FRAME.ppm...` (CSV on stdout)
- Integrated system: `./build/crop_guard --investigate [--min-cm=20 --confirm=2 --cooldown-s=30 --clip-s=3 --inv-out=data/investigations.csv --worker=PATH]`; worker alone: `./build/crop_investigate --clip-s=3`
- System log: always on, `--log=data/system.log --heartbeat-s=3600 --fault-echoes=10 --pir-stuck-s=600` (heartbeat max 3600)
- Feature evaluation: `./build/crop_feval --labels=labels.csv features.csv` (labels: `<run dir>/,bird|none|skip`, frame lines override)

## Architecture

- `src/gpio_backend.h`: GPIO interface (read/write/wait_edge) with pin constants (PIR=26, TRIG=23, ECHO=24, BCM).
- `src/gpio_libgpiod.c`: real backend. All inputs are requested with the internal **pull-down** (the PIR does not drive its output low at rest; without it the line floats and noise reads as motion). In irq mode, inputs use both-edge detection with kernel CLOCK_MONOTONIC timestamps; in poll mode they are plain inputs.
- `src/gpio_mock.c` / `gpio_mock.h`: in-memory backend with a FIFO of scripted, timestamped edges for tests.
- Pure logic, no GPIO: `hcsr04.c` (echo tracker: width→cm, range, 30 ms timeout), `pir.c` (motion state machine; debounced events keep the original edge timestamp), `csv.c` (RFC 4180 row formatting, `CSV_HEADER`), `metrics.c` (nearest-rank percentiles, histogram). `event.h` defines the record stored per event.
- `pipeline.c`: the event loop. **irq:** it blocks in `wait_edge` until the earliest deadline (debounce, echo timeout, next trigger, end of run, 100 ms max). **poll:** it samples the PIR every `poll_interval_ns`, and ranging busy-reads ECHO (blocking PIR sampling). Each event becomes an `event_record` and goes to `csv_store` (append-only, fsync per row). Time comes from `mono_clock` (real CLOCK_MONOTONIC, or the mock's virtual clock).
- Benchmark (`tools/`): `stimulus.c` (separate process; toggles GPIO5 and logs CLOCK_MONOTONIC before/after each write; spaces edges from the *actual* previous edge), `analyze.c` (pairs edges with the receiver's CSV via `src/latency_match.c`; uses `metrics.c`), `bench.sh` (orchestration). The receiver is `crop_guard --pir-pin=6 --range=off`. `crop_guard` prints `cpu user_us/sys_us/wall_us/cpu_pct` from getrusage.
- Integration: `range_policy` (`RANGE_ON_MOTION` is the default in the CLI) gates HC-SR04 triggering on the PIR's committed level. `pipe_ctx` holds the scheduling state (`next_trig`, `last_trig`, `motion`, `alerted`). `emit_distance` stores one `EV_THREAT` per motion episode when motion is active and an `HCSR04_OK` reading is ≤ `alert_cm`.
- `gpio_mock` also simulates the HC-SR04 (`gpio_mock_set_echo`: a TRIG falling edge schedules an ECHO pulse) and the cost of a read (`gpio_mock_set_read_cost`), so busy-poll loops advance virtual time. Mock pipeline tests share `tests/mock/harness.h`.
- `main.c`: CLI and SIGINT/SIGTERM handling. There is no SA_RESTART, so blocking waits are interrupted.
- Camera (Phase 7, standalone; no link to sensors/pipeline): `camera.c` (pure: argv, filenames, list-cameras parsing, dir/file checks), `proc.c` (fork/execvp/waitpid with a CLOEXEC errno pipe, deadline → SIGINT → SIGKILL), `camera_run.c` (`cam_check_available`, `cam_record`, `cam_verify_ffprobe`), `cam_main.c` (`crop_cam`). It runs `rpicam-hello`/`rpicam-vid` (the `libcamera-*` names are not installed). Tests use `tests/mock/fakes/fake_rpicam.c` (mode set by `FAKE_CAM_MODE`). Design: `docs/camera.md`.
- Frame extraction (Phase 8, slice 1; independent of detection): `frames.c` (pure: ffmpeg argv with `file:` prefixes and `-n`, run-dir names, input checks, frame counting), `frames_run.c` (`frames_extract`: reuses `proc.c` and `cam_check_dir`; writes `<run>.part`, then renames it on success), `frames_main.c` (`crop_frames`). Raw `.h264` gets `-f h264 -framerate 30` (there are no timestamps in the stream). Tests use `tests/mock/fakes/fake_ffmpeg.c` (`FAKE_FFMPEG_MODE`). Design: `docs/frames.md`.
- Visual features (Phase 8, slice 2; measurement only, no classifier, not linked to the camera): `imgfeat.c` (own P6 loader; luma/brightness, HSV colour + hue histogram, Sobel edges, Otsu/Sauvola/frozen-KNN masks, 8-connected union-find regions with shape stats; one workspace malloc per frame), `imgfeat_main.c` (`crop_features`, links `-lm`). Named `imgfeat`, not `features`, because `src/features.h` would shadow glibc's `<features.h>` under `-Isrc`. Design: `docs/features.md`.
- Feature evaluation (Phase 8, slice 3; measurement only): `feval.c` (pure: RFC 4180 splitter, labels file with run-directory and frame entries, frame-CSV loader, Mann-Whitney AUC, best single threshold, leave-one-run-out balanced accuracy, where a run is a frame's directory), `feval_main.c` (`crop_feval`). Frames that built a KNN background must not be labelled. Design: `docs/feval.md`.
- Integration (slice 1): `pipeline_config.hooks` (optional `on_event`/`on_tick`; NULL = unchanged behaviour) feed `inv_session` (`investigator.c`): `inv_policy` (`investigate.c`, pure: PIR motion AND `confirm` consecutive echoes in [min_cm, alert_cm], one per episode, cooldown) and `inv_runner` (spawns `crop_investigate` via `proc_spawn`, reaps with `proc_poll`, watchdog SIGINT→SIGKILL, writes one row per investigation to `investigations.csv`). The worker (`investigate_main.c`) chains `cam_record` → `frames_extract` → Sauvola `fx_compute` → `cls_sauvola_rule` (`classify.c`, provisional, from HW-FE-1 proxy data). Tests: `tests/mock/test_investigation.c` with `fakes/fake_investigate.c` (`FAKE_INV_MODE`). Design: `docs/integration.md`.
- Logging (slice 2): `runlog.c` (key=value lines, one write+fsync each, quoting, warn/error mirrored to stderr; named to avoid `<syslog.h>`), `monitor.c` (cumulative counts rebuilt at startup by scanning the sensor and results CSVs; faults hcsr04/pir/camera/storage logged once at start and once at recovery; heartbeat from the tick hook on the pipeline clock, no catch-up). `main.c`'s `app_ctx` dispatches hooks to the monitor, then `inv_session`. `investigations.csv` has `event_id` first (continued from the file's max; slice-1 files without it are refused, untouched); `inv_runner_config.on_done` reports each row. Tests: `tests/unit/test_runlog.c`, `test_monitor.c`, `tests/mock/test_logging.c`. Design: `docs/logging.md`.
- Physical-hardware procedures: `tests/hw/README.md`. Append every hardware run to `tests/hw/RESULTS.md`, and only record checks that actually ran.
- Test separation is enforced at link time: `tests/unit` (software-only) links only the logic objects; `tests/mock` adds `gpio_mock`. Neither links libgpiod. Shared helpers: `tests/test_util.h` (`CHECK`, `CHECK_NEAR`, `TEST_DONE`).
- Wiring (BCM and physical pins), the ECHO voltage divider and the pull-down: `docs/wiring.md`. The code uses BCM numbers; Python `GPIO.BOARD` uses physical ones (PIR = physical 37 = GPIO26).
- Milestone 1 requirements → evidence, and the known gaps: `docs/milestone1.md`.
