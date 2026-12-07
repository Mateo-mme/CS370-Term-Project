# Slice 2: event storage and logging

`crop_guard` keeps three append-only files. Every row or line is written with a single `write()` and `fsync()`ed, so a crash or power cut loses at most the row in flight.

| File (default) | What | One row/line per |
|---|---|---|
| `data/events.csv` (`--out`) | sensor events: `t_mono_ns,t_wall_iso,mode,event,distance_cm,echo_ok,latency_ns` | PIR `motion_start`/`motion_end`, HC-SR04 `distance` (empty distance = no echo), `threat` |
| `data/investigations.csv` (`--inv-out`, with `--investigate`) | unified result: **`event_id`**, trigger time, PIR episode start, distance, close readings, status, **verdict**, frame stats, **video**, frames dir, worker log | investigation, including failed ones |
| `data/system.log` (`--log`) | the system log (below) | startup, heartbeat, investigation, fault, recovery, error, shutdown |

## Event ids
`event_id` is the first column of `investigations.csv`: 1, 2, 3, … across restarts. At startup `crop_guard` continues after the largest id in the file; a torn last line is skipped.

A results file from slice 1 has no `event_id` column. `crop_guard` refuses to append to it, and logs an error saying so, instead of mixing two formats. The file is left untouched: move it aside or use another `--inv-out`.

To link an investigation to its sensor readings, match `t_motion_mono_ns`/`t_trigger_mono_ns` against `t_mono_ns` in the sensor CSV. Both use the same CLOCK_MONOTONIC.

## System log format
One line per event, `key=value` fields after a UTC timestamp:
```
2026-12-07T15:42:51.123456Z level=info event=startup pid=1234 mode=irq ... total_investigations=11 ...
2026-12-07T15:43:00.400000Z level=info event=investigation event_id=12 inv_id=inv_20261207T084251_000 pir=1 distance_cm=18.29 classification=bird video=data/video/cam_20261207T084251_000.h264 status=ok total_ms=13211 stored=yes
2026-12-07T16:42:51.200000Z level=info event=heartbeat seq=1 uptime_s=3600 faults=none last_event_age_s=12.3 new_motion_episodes=4 ... total_motion_episodes=40 ...
2026-12-07T16:50:00.000000Z level=warn event=sensor_fault sensor=hcsr04 reason=no_echo readings=10
2026-12-07T16:50:09.000000Z level=info event=sensor_recovered sensor=hcsr04 down_s=9.0
2026-12-07T17:00:00.000000Z level=info event=shutdown reason=signal uptime_s=8229 faults=none run_events=812 ... total_investigations=13 ...
```
- **Levels:** `info`, `warn` or `error`. `warn` and `error` lines are also printed to stderr.
- **Quoting:** a value that is empty or contains a space, `"`, `=`, `\` or a control character is double-quoted. Inside quotes, `"` and `\` are escaped, and control characters are written as `\n`, `\t`, `\xHH`.
- **Length:** a line longer than 4096 bytes keeps only its complete fields and ends with `truncated=1`.

| event | When | Main fields |
|---|---|---|
| `startup` | after all files and GPIO lines are open | pid, mode, backend, range, alert/min cm, confirm, cooldown, `next_event_id`, file paths, `total_*` restored counts |
| `investigation` | each result row (`warn` if status ≠ ok) | `event_id`, `inv_id`, `pir=1`, `distance_cm`, `classification` (bird / no_bird / unknown / none), `video`, `status`, `total_ms`, `stored` |
| `heartbeat` | every `--heartbeat-s` (default 3600, max 3600) | `seq`, `uptime_s`, active `faults`, `last_event_age_s`, `new_*` counts since the last heartbeat, `total_*` counts |
| `sensor_fault` / `sensor_recovered` | see below | `sensor`, `reason`, `down_s` |
| `storage_error` / `storage_recovered` | a sensor-CSV or results-CSV write failed / succeeded again | `reason`, `failed_rows`, `down_s` |
| `error` | startup failures (log/CSV/results/GPIO), GPIO failure during the run | `component`, `msg`, `errno` |
| `shutdown` | at exit, including error exits after the log opened | `reason` (duration / signal / error), `uptime_s`, `faults`, `run_*` counters, `total_*` counts |

## Cumulative counts
`total_*` counts cover everything stored in the current `--out` and `--inv-out` files, not just this run. At startup they are rebuilt by scanning those files, so the CSVs remain the single source of truth and nothing else can go stale. The scan reads the whole sensor CSV once at startup; its time on a large file has not been measured yet.

The counted fields are:
- `motion_episodes`, `distance_readings`, `range_timeouts`, `threats`
- `investigations`, `inv_ok`, `inv_failed`, `bird`, `no_bird`, `unknown`
- `faults` (faults raised since this start; faults are not stored in the CSVs)

## Faults and recovery (`src/monitor.c`)
A fault is logged once when it starts and once when it ends; it is never repeated while active.

| Sensor | Fault when | Recovered when | Option |
|---|---|---|---|
| `hcsr04` | N readings in a row without a valid echo (timeout or out of range) | the next valid echo | `--fault-echoes` (10) |
| `pir` | motion held continuously for N s | `motion_end` | `--pir-stuck-s` (600) |
| `camera` | 2 investigations in a row with status ≠ ok (Ctrl-C `interrupted` does not count) | the next `ok` | — |
| storage | a CSV write fails | the next successful write to that file | — |

GPIO read/write/wait errors stop the pipeline, as before, and are logged as `error component=gpio` followed by `shutdown reason=error`.

**Limits:**
- **Open field:** if nothing lies within the HC-SR04's range (about 4 m), every reading is a timeout, so an `hcsr04` fault is reported. The mount must face a background, as it does in the current setup.
- **False PIR triggers:** the chattering seen on 2026-12-07 (Wi-Fi interference: a pulse every ~5.5 s) is not a "stuck" fault. It shows up as a high `new_motion_episodes` in the heartbeat.
- **Heartbeat during the final investigation:** the heartbeat comes from the pipeline tick. While `crop_guard` waits for the last investigation at exit (at most clip + 60 s), no heartbeat is written.
