# Soak preparation and validation (slice 4)

The goal is to show that the complete system (`crop_guard --arch=multi --investigate`) runs
unattended for 48 hours. Before the official run, a short validation run must pass
(HW-SOAK-0 in `tests/hw/README.md`). The brief asks for one hour; **the user shortened it to
20 minutes**. All the checks are the same; only the duration differs.

## Tools

| Tool | What it does |
|---|---|
| `tools/soak.sh preflight` | PASS/WARN/FAIL before a run: binaries up to date (`make -q`), nothing else holds the GPIO lines, `crop_guard --probe`, `crop_cam --check`, free space against the 48 h worst case, NTP synchronized, linger on, Wi-Fi state (recorded because earlier PIR false triggers correlated with Wi-Fi) |
| `tools/soak.sh start NAME [crop_guard args]` | Starts the systemd user unit `crop-soak-NAME`. Files go to `data/soak/NAME/`. Refuses a NAME whose directory already has a run |
| `tools/soak.sh status NAME` | Unit state, last heartbeat, warning count, row counts, free space |
| `tools/soak.sh inject NAME pir\|hcsr04` | `tools/inject.sh` with the run's pid file (SIGKILL to one sensor process) |
| `tools/soak.sh stop NAME` | `systemctl --user stop`: SIGTERM to crop_guard, then the orderly `shutdown reason=signal` line |
| `tools/soak.sh check NAME [opts]` | `build/crop_soakcheck --dir=data/soak/NAME` (below) |
| `tools/soak.sh evidence NAME [opts]` | Writes `data/soak/NAME/evidence.txt`: verbatim log lines for grading (startup; first, last and every 12th heartbeat, `EVERY=n` to change; heartbeats with a fault or a process not up; every warn/error, process, degraded/restored, sensor and storage line; shutdown), then the `check` output. The full `system.log` remains the record |

`start` runs, without a shell (each argument is passed as a separate word):

```
build/crop_guard --investigate --min-cm=15 --alert-cm=24 --quiet --frames=delete --resource-s=60
                 --out=D/events.csv --inv-out=D/investigations.csv --log=D/system.log
                 --resources=D/resources.csv --pid-file=D/crop_guard.pids  [your args]
```

Later options override the defaults, e.g. `--heartbeat-s=120` or `--duration-s=172800`. The
exact command is saved in `D/command.txt`. stdout and stderr go to the journal
(`journalctl --user -u crop-soak-NAME`).

Unit properties:
- `KillMode=mixed`: SIGTERM goes to crop_guard only. crop_guard then stops its sensor
  processes and the worker itself. With the default mode they would also get SIGTERM
  directly, and their exits would be logged as faults.
- `Restart=on-abnormal`, `RestartSec=5`: crop_guard is restarted only after a crash or a
  signal it did not handle, never after a normal or duration exit. A restart shows as a
  second `startup` line, which the checker reports as WARN. The restarted run continues
  the same files: counts and event ids carry on.
- `TimeoutStopSec=60`: time to finish a running investigation's shutdown.
- Linger is on, so the unit survives logging out.

## Disk space

| Item | Size (measured) |
|---|---|
| video per investigation (3 s) | ~1.4 MB (0.9 MB for 2 s) |
| frames per investigation (6 PPM) | ~5–6 MB: **deleted** with `--frames=delete` once classified; kept if classification failed |
| sensor CSV row | ~70 B; ranging only during motion (≈10 rows/s while motion lasts) |

The preflight worst case for 48 h assumes:
- one investigation every 40 s (30 s cooldown + ~10 s run): 4 320 × 1.5 MB;
- continuous ranging: 10 rows/s × 70 B;
- 100 MB of logs.

That totals ≈ 6.7 GB. 20.7 GB was free on 2026-12-07, which is enough even in that case.

Two guards stop the card from filling up:
- **Frames are deleted** after classification. The empty frame directory stays (it holds the
  ffmpeg log). Frames can be re-extracted from the video with `crop_frames`.
- **Free-space floor** `--min-free-mb` (default 1024). The monitor checks free space every
  10 s. Below the floor it logs `storage_low` and skips investigations, logging
  `investigation_skipped reason=storage_low` for each. Sensors, CSV and logging continue.
  `storage_ok` is logged when space is back.
- Every `startup` and `heartbeat` line carries `disk_free_mb`. The checker projects the
  observed rate over 48 h.

## Checker (`crop_soakcheck`)

```
build/crop_soakcheck --dir=data/soak/NAME [--min-duration-s=1200] [--heartbeat-s=N]
                     [--resource-s=N] [--horizon-h=48]
```

It prints one line per check and exits 0 only if nothing FAILs. The intervals are read from
the `startup` line unless they are given.

| Check | PASS when | FAIL / WARN |
|---|---|---|
| duration | first `startup` → last line ≥ `--min-duration-s` | WARN if crop_guard started more than once |
| shutdown | last line is `event=shutdown reason=signal\|duration` | FAIL if missing or `reason=error` |
| events | `events.csv` has rows; `run_store_errors=0`; CSV counts = the shutdown line's `total_*` | WARN if the counts differ |
| heartbeats | ≥ duration/interval − 1 heartbeats; no gap (startup → first, between, last → shutdown) > min(interval + 10 s, 3601 s): "at least hourly" whatever `--heartbeat-s` says; every heartbeat has `total_motion_episodes`, `total_distance_readings`, `proc_crop_guard=up`, `rss_kb_crop_guard` and, under `arch=multi`, `proc_pir` (and `proc_hcsr04` unless `range=off`) | FAIL (runs logged before these fields existed, e.g. val20b, now fail this) |
| resources | rows for crop_guard (gap ≤ interval + 10 s) and, under `arch=multi`, pir and hcsr04 (gap ≤ 2 × interval + 10 s: a restarted child misses at most one sample). RSS from each pid's second sample on, because the first may be taken before `exec` | WARN if RSS grew > 20 % and > 1 MiB, or a child gap is too long |
| faults | ≥ 1 `sensor_fault` or `process_exit` happened, and each one recovered (`sensor_recovered`, `process_up`, `restored`) | FAIL if none was exercised or one is still open; WARN if `faults≠none` at shutdown (e.g. a camera fault) |
| fault_length | INFO: the longest degraded period and the longest sensor fault; notes when it is under 10 min (the brief's unplug length; a `kill -9` also meets the requirement) | — |
| storage | free space at the end minus 48 h × the observed MiB/h stays ≥ the floor; no `storage_low` | FAIL |
| investigations | INFO: count, ok/failed, verdicts, skipped for storage | WARN if there were none |

The storage projection from a 20-minute run is rough. The disk rate depends on how often
something triggers, so the 48 h run's own heartbeats are the real record.

## What was run so far

See `tests/hw/RESULTS.md`, section "Soak preparation (slice 4)". These were short
development runs only. HW-SOAK-0 (20 min) and HW-SOAK-48 are for the operator.

## Limitations

- Power loss or a kernel crash cannot write a shutdown line. The checker then FAILs
  "shutdown", which is correct: the run was not orderly.
- A dead or disconnected PIR still reads as "no motion" (see `docs/supervision.md`). The
  disconnected-sensor test uses the HC-SR04, whose fault is detectable.
- The checker only reads files. It does not compare `events.csv` timestamps with the
  heartbeats.
