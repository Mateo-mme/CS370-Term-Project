# Camera capture (Phase 7): standalone component

`build/crop_cam` checks that the Arducam OV5647 is available and records
videos of a set length into a known directory, reporting each failure
with its own status. It is **standalone**: there is no link to the PIR, the HC-SR04,
`crop_guard`'s pipeline, or bird detection. Integration is a later phase.

## Camera software on this Pi

| Item | Value |
|---|---|
| OS | Raspberry Pi OS, Debian 13 "trixie", kernel 6.18 |
| Utilities | `rpicam-apps` 1.15.0 (`rpicam-hello`, `rpicam-vid`, `rpicam-still`) on libcamera 0.8.0 |
| Not installed | `libcamera-*` (the old names) and `raspivid` (legacy stack) |
| `config.txt` | `camera_auto_detect=0`, `dtoverlay=ov5647,rotation=180` |
| Validation tool | `ffprobe` (FFmpeg 7.1) |

libcamera's own API is C++ only. To keep the project in C, `crop_cam` runs the
installed utilities as **child processes**.

## Files

| File | Role |
|---|---|
| `src/camera.h/.c` | Pure logic, with no processes: status codes, config, the rpicam-vid argv, filenames, `--list-cameras` parsing, directory checks, and file-header validation |
| `src/proc.h/.c` | Generic `fork`/`execvp`/`waitpid` control: spawn, capture output, wait with a deadline |
| `src/camera_run.h/.c` | Public API: `cam_check_available`, `cam_record`, `cam_verify_ffprobe` |
| `src/cam_main.c` | The `crop_cam` CLI |
| `tests/unit/test_camera.c` | Software-only tests |
| `tests/mock/test_camera_proc.c`, `tests/mock/fakes/fake_rpicam.c` | Mocked-process tests that run a fake rpicam written in C |

## Usage

```sh
make                                              # also builds build/crop_cam
./build/crop_cam --check                          # is the camera really there?
./build/crop_cam --record --duration-s=5 --mkdir --verify
./build/crop_cam --record --duration-s=5 --repeat=10 --verify
./build/crop_cam --record --format=mp4 --duration-s=5
```

Videos go to `data/video/` (change it with `--dir`; `data/` is git-ignored):

- `cam_YYYYmmddTHHMMSS_NNN.h264` is the recording.
- `….h264.log` holds rpicam-vid's own output.
- `….h264.part` is a recording that did not complete, kept for inspection.

The exit status is 0 on success, otherwise the `cam_status` number:

| # | Status | # | Status |
|---|---|---|---|
| 1 | invalid arguments | 9 | could not start camera process |
| 2 | camera utility not installed / not executable | 10 | camera process exited with an error |
| 3 | no camera detected | 11 | camera process killed by a signal |
| 4 | camera query failed | 12 | camera process did not stop in time |
| 5 | output directory does not exist | 13 | recording interrupted (Ctrl-C) |
| 6 | output directory not writable | 14 | recording produced no data |
| 7 | not enough free space | 15 | recording is not a valid video |
| 8 | output file cannot be created | 16 | recording could not be saved |

Play a recording with `ffplay data/video/<file>.h264` or `vlc <file>`. To copy it
to a laptop, use `scp`. Raw H.264 has no timing information, so some players
assume 25 fps. Use `--format=mp4` if a player has trouble with it.

## How it works

**Availability check (`cam_check_available`).** This runs `rpicam-hello --list-cameras`
(15 s timeout) and parses its output for the line `0 : ov5647 [...]`. The executable
existing is *not* enough: the utility has to enumerate the sensor through
libcamera.
- An exec failure (ENOENT, EACCES) means the utility is not installed.
- "No cameras available!", or the requested index being missing, means no camera.
- A non-zero exit, a timeout or unrecognised output means the query failed.

**Child process management (`proc.c`).**
1. `proc_spawn` creates a pipe with both ends close-on-exec, then calls `fork()`.
2. The child:
   - gets its own process group (`setpgid`);
   - redirects stdin to `/dev/null`, and stdout and stderr to the `.log` file (`dup2`);
   - calls `execvp(argv[0], argv)`.
3. If `exec` fails, the child writes `errno` into the pipe and calls `_exit(127)`. A successful
   `exec` closes the pipe, so the parent's `read()` returns 0. This tells "could not start"
   apart from "started and failed".
4. Arguments are passed as a vector, never through `system()` or a shell, so a path with
   spaces or `;$(...)` is just a filename.
5. `proc_wait` polls `waitpid(pid, WNOHANG)` every 20 ms (EINTR is retried), so the
   parent stays responsive to Ctrl-C and to its watchdog. It always reaps the child,
   so no zombies are left. The result is decoded with `WIFEXITED`/`WEXITSTATUS`/`WIFSIGNALED`/`WTERMSIG`.

**Duration control.**
- **Primary:** `rpicam-vid -t <ms>` stops itself after the duration and closes the file.
- **Backstop (watchdog):** if the child is still running at *start + duration + 10 s*
  (the camera takes about 2 s to start), the parent sends `SIGINT`. rpicam-vid
  finishes the file on SIGINT. After a 3 s grace period the parent sends `SIGKILL`.
- **Ctrl-C:** the child is in its own process group, so only `crop_cam` receives the
  terminal's SIGINT. Its handler sets a flag (no `SA_RESTART`), and `proc_wait` forwards
  `SIGINT` to the child. The partial file is kept as `.part`.

**Saving.**
1. Before starting, the parent checks the directory: it exists (or `--mkdir`), is a directory, is writable,
   and `statvfs` shows at least 2× the expected size free.
2. The parent claims a unique name with `open("<name>.part", O_CREAT|O_EXCL)`. The name is a timestamp
   plus a sequence number, and an existing name is skipped, so nothing is overwritten.
3. rpicam-vid writes the `.part` file.
4. After a clean exit and validation, the parent `fsync`s the file, `rename`s it from `.part` to the final name, and
   `fsync`s the directory. A video only ever appears under its final name once it is complete
   and on disk.

**Validation: what "valid" means here.**
1. The file exists and is non-empty. If not: "no data".
2. The file starts with an H.264 Annex-B start code (`00 00 00 01`), or with an MP4 `ftyp`
   box. If not: "not a valid video". This is only a header check.
3. `--verify` runs `ffprobe -v error -count_frames -select_streams v:0
   -show_entries stream=nb_read_frames -of csv=p=0 <file>` as another child process.
   ffprobe decodes the whole stream, and at least one decoded frame is required. Only this step shows the
   video is decodable; without `--verify` the tool prints "not decoded".

## Known limitation

`--list-cameras` reads what the driver found at boot. It does not stream. In
one earlier manual test the sensor was listed, but streaming failed with I²C
`-5` errors ("Device timeout"), caused by a loose ribbon cable. `crop_cam --check` would
have passed in that state, and the *recording* step is where such a fault shows up
(exit error, no data, or timeout). That exact fault has not been reproduced since the
cable was reseated, so how it would be classified is untested.
