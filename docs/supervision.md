# Process supervision, resource monitoring and fault recovery (slice 3)

This slice implements **Mechanism E** from the design document (`problemMemo.md`):
"motion and distance sensor work in separate processes … share information
through IPC". **Mechanism B** (interrupt-driven input) is still used inside each
sensor process: the children run the same `pipeline_run` loop with kernel edge
events.

## Processes

```
crop_guard --arch=multi (default)        supervisor, fusion, storage, log, investigations
 ├─ crop_sensor --sensor=pir             owns GPIO26 only (irq edges)
 │      stdout ──► hello, ev motion_start/motion_end, hb (1 s)
 ├─ crop_sensor --sensor=hcsr04          owns TRIG/ECHO only
 │      stdout ──► hello, ev distance, hb (1 s)
 │      stdin  ◄── range on | range off   (EOF = crop_guard is gone: exit)
 └─ crop_investigate                     per investigation (unchanged)
```

- Every child is started with `fork`/`execvp` (`proc_spawn_piped`, no shell). It
  gets its own process group, and its stdin and stdout are pipes. All pipe ends
  are close-on-exec, so no child inherits another child's pipes.
- **IPC** (`src/ipc.c`) is one text line per message. Times are CLOCK_MONOTONIC
  nanoseconds, which is system-wide, so a child's edge timestamps are directly
  comparable with the parent's clock.

  | Line | Direction | Meaning |
  |---|---|---|
  | `hello <sensor> pid=<n>` | child → parent | lines opened, working |
  | `ev motion_start t=<ns> lat=<ns>` / `ev motion_end …` | pir → parent | debounced PIR change (same timestamp and latency the single-process pipeline stores) |
  | `ev distance t=<ns> lat=<ns> cm=<f> ok=<0\|1>` | hcsr04 → parent | one reading (timeouts: `cm=-1 ok=0`) |
  | `hb t=<ns> events=<n>` | child → parent | heartbeat, every 1 s |
  | `err <reason> <text>` | child → parent | just before a deliberate exit, e.g. `err gpio_unavailable` |
  | `range on` / `range off` | parent → hcsr04 | motion gating |

  Malformed lines are counted (`ipc_errors` in the log at shutdown), not
  acted on. A line longer than 256 bytes is dropped whole, never split.
- **crop_guard is the single writer** of `data/events.csv`. It rebuilds each
  `event_record` from the IPC lines, so the CSV format is unchanged, and applies
  the threat fusion (the same rule as `pipeline.c`: motion + a valid echo ≤
  `--alert-cm`, once per episode). Then it calls the same hooks as before
  (monitor, investigations).
- **Motion gating:** the parent sends `range on` at `motion_start` and
  `range off` at `motion_end` (`--range=motion`), or `range on` once
  (`--range=always`). With `--range=off` the HC-SR04 process is not started.
- The parent's loop is one `poll()` on the children's stdout pipes, timeout
  ≤ 100 ms. It never blocks longer, so supervision, heartbeats and
  investigations keep running whatever a child does.
- `SIGPIPE` is ignored in all processes. A write to a dead peer fails with
  `EPIPE`, which the code handles: the child exits, or the parent's liveness
  checks see the death.
- `--arch=single` keeps the old one-process path (`pipeline_run` with all three
  lines). `tools/bench.sh` uses it, so the Mechanism-B latency numbers stay
  comparable with the earlier runs.

## Supervision (`src/supervisor.c`)

Per child: **start → up (after `hello`) → down → wait (backoff) → start …**

| Detection | How | `reason=` in the log |
|---|---|---|
| exited / crashed / killed | `waitpid(WNOHANG)` each loop iteration | `exit:N`, `signal:N` |
| GPIO lines busy or missing | child prints `err gpio_unavailable`, exits 3 | `exit:3(gpio_unavailable)` |
| GPIO failure while running | child prints `err gpio_error`, exits 4 | `exit:4(gpio_error)` |
| hung (alive, silent) | no line for 5 s (heartbeat is 1 s) → SIGKILL, reap | `hung` (or `no_hello` if it never said hello) |
| stdout closed but alive | EOF on the pipe; 200 ms grace for the exit status, then SIGKILL | `closed_stdout` |
| cannot be started | exec error through the CLOEXEC error pipe | `exec:<strerror>` |

- **Restart:** exponential backoff of 1, 2, 4 … 60 s (capped). The sequence
  starts again once a child has stayed up for 60 s. A sensor that is
  permanently unavailable is therefore retried once a minute, not in a tight loop.
- On a normal stop, crop_guard closes each child's stdin. The child exits on
  EOF; after 1 s it gets SIGKILL. Every child is reaped, so no zombies remain.
  If crop_guard itself dies, the children see EOF on stdin and exit.
- `data/crop_guard.pids` (`--pid-file`) lists `crop_guard`, `pir` and
  `hcsr04` with their current pids (0 = not running). It is rewritten
  (tmp + rename) whenever a child starts or stops, and removed at the end.

## Degraded operation

The parent decides what the investigation rule (`investigate.c`) may use. Every
change is logged as `degraded mode=…` (warn) or `restored mode=both` (info).

| Situation | Mode | Behaviour |
|---|---|---|
| both processes up, no hcsr04 fault | `both` | normal: PIR motion AND `--confirm` echoes in [min, alert] cm |
| PIR process down | `distance_only` | HC-SR04 told to range continuously; `--confirm` consecutive in-band echoes start an investigation; leaving the band ends the "episode" |
| HC-SR04 process down, or the monitor's `hcsr04` fault (no valid echo for `--fault-echoes` readings, e.g. unplugged) | `motion_only` | each `motion_start` may start an investigation (no distance; the CSV `distance_cm` is empty and the log says `distance_cm=none`) |
| both down | `none` | no investigations; supervision, heartbeats and storage continue |

- Busy and cooldown carry over across a mode change, so there is never a second
  worker. The evidence (reading count, episode) starts again from scratch.
- No threat fusion happens while the PIR process is down. Its motion state is
  reset when it goes down, so a stale "motion" cannot create threats.
- At startup, no `degraded` verdict is given for the first 5 s while the
  children come up.
- The `investigation` log line has `trigger=both|distance_only|motion_only`.

## Resource monitoring (`src/procstat.c`)

Every `--resource-s` (default 60, 1–3600) crop_guard reads `/proc/<pid>/stat`
(utime + stime) and `/proc/<pid>/status` (VmRSS) for itself, both sensor
processes and a running `crop_investigate`. It appends one row per process to
`data/resources.csv` (`--resources`), with one write and fsync per row:

```
t_wall,process,pid,rss_kb,cpu_pct,cpu_s_total
```

- `cpu_pct` is the share of one CPU since the previous sample *of the same pid*.
  It is empty on a pid's first sample, for example right after a restart.
- Every heartbeat adds `rss_kb_<proc>`, `cpu_pct_<proc>` (latest sample) and
  `peak_rss_kb_<proc>`, `peak_cpu_pct_<proc>` (whole run).
- A final sample of crop_guard is taken at shutdown, so short runs have a row too.

## Fault injection

```sh
tools/inject.sh pir      # SIGKILL the PIR process (pid from data/crop_guard.pids)
tools/inject.sh hcsr04   # SIGKILL the HC-SR04 process
```

The script kills only a pid whose `/proc/<pid>/cmdline` is
`crop_sensor … --sensor=<name>`, so a stale pid file cannot hit another
process. The physical fault for the soak is unplugging the HC-SR04 ECHO wire
(→ `sensor_fault sensor=hcsr04` → `degraded mode=motion_only`).

Expected log sequence for a kill:

```
level=warn event=process_exit name=pir pid=… reason=signal:9 failures_in_row=1 restart_in_s=1.0
level=warn event=degraded mode=distance_only pir=down hcsr04=up
level=info event=process_start name=pir pid=… attempt=2
level=info event=process_up name=pir pid=… restarts=1
level=info event=restored mode=both pir=up hcsr04=up
```

## Measured so far (Pi 3B, 2026-12-07; `tests/hw/RESULTS.md`)

Short development runs only (12–14 s), not the soak:
- Both kills were detected, degraded, restarted after 1.0 s and restored.
- A busy PIR line gave `exit:3(gpio_unavailable)` with backoff of 1, 2, 4 s, and
  recovery once the line was free.
- RSS: crop_guard ≈1.6 MB, each sensor ≈1.5 MB. CPU ≤ 1 % per process while
  ranging continuously.

Not measured yet: the ≥ 1 h soak (HW-SUP-3), the unplugged HC-SR04 (HW-SUP-2),
and whether `--arch=multi` changes the latency or CPU against `--arch=single`.

## Limitations

- A dead or disconnected PIR still reads as "no motion": the pull-down holds
  the line low. Only a PIR stuck high is detected (`--pir-stuck-s`). This is
  unchanged from the earlier failure table.
- With `--range=motion`, an hcsr04 fault can only recover during motion,
  because that is when readings are taken.
- Nothing restarts crop_guard itself (systemd could; not set up). If it dies,
  its children exit on stdin EOF.
- The camera worker's own children (`rpicam-vid`, `ffmpeg`) are not sampled,
  so the worker's RSS/CPU excludes them.
- A child sampled right after `fork` can show a small RSS (320–580 kB seen)
  before `exec` has finished loading.
