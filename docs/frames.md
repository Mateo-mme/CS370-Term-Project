# Frame extraction (Phase 8, slice 1)

`build/crop_frames` turns recordings from `crop_cam` into still images, one
frame per chosen interval, so that later slices can run (and measure) bird
detection on single images. It knows nothing about detection, and it never
writes to the source video.

## Why it looks like this on a Pi 3B

- **FFmpeg as a child process.** FFmpeg 7.1 is installed. There are no libav, libjpeg,
  libpng or OpenCV development headers, and decoding H.264 in our own C code is
  out of scope. So `crop_frames` runs `ffmpeg` with `fork`/`execvp`/`waitpid`
  (through `src/proc.c`, shared with `crop_cam`), never through `system()` or a shell.
- **PPM output by default.** Binary PPM (P6) is a tiny text header plus raw RGB
  bytes. A later C detector can read it in about 30 lines with no image library.
  `--format=jpg` is for looking at or labelling frames by eye.
- **Downscaled to 640 px wide by default.** A 640×480 PPM is 921 615 B, against about 3.8 MB at the
  full 1296×972. That cuts later per-pixel CV work and SD-card use by about 4×.
- **Sparse sampling (1 frame per second by default), offline.** Software H.264 decoding
  is the expensive step on the A53 cores. Extraction runs after recording, never while
  capturing.
- **Raw `.h264` has no timestamps.** FFmpeg would assume 25 fps, so for `.h264`/`.264`
  input `crop_frames` passes `-f h264 -framerate 30` (crop_cam's rate; change it with
  `--raw-fps`). Otherwise "one frame every N ms" would drift.

## Usage

```sh
make                                          # also builds build/crop_frames
./build/crop_frames data/video/cam_20261206T234802_000.h264
./build/crop_frames --interval-ms=200 VIDEO   # 5 frames per second of video
./build/crop_frames --every-n=15 VIDEO        # every 15th decoded frame
./build/crop_frames --format=jpg --width=0 VIDEO   # full-size JPEGs for viewing
./build/crop_frames data/video/*.h264         # several videos, with a summary line
```

Output: `data/frames/<video stem>_<YYYYmmddTHHMMSS>_<NNN>/frame_000001.ppm …`,
plus `ffmpeg.log` (ffmpeg's error output) in the same directory.

**No overwriting, ever.**
- Every run creates a **new** directory with `mkdir()`. That call either creates the directory or fails with
  EEXIST, in which case the next sequence number is tried.
- FFmpeg is run with `-n` (never overwrite).
- So extracting the same video twice gives `…_000` and `…_001`, and the first set of frames is untouched.

**Publishing.** A run writes into `<run>.part` and is renamed to `<run>` only once
ffmpeg has exited 0 and at least one frame exists. A failed run stays as `.part`
for inspection.

**Exit status:** 0 if every video succeeded, otherwise the status of the last failure:

| # | Status | # | Status |
|---|---|---|---|
| 1 | invalid arguments | 8 | could not start ffmpeg |
| 2 | input video does not exist | 9 | ffmpeg exited with an error |
| 3 | input video is empty | 10 | ffmpeg killed by a signal |
| 4 | input video is not readable | 11 | ffmpeg did not finish in time (`--timeout-s`, default 300) |
| 5 | ffmpeg not available | 12 | interrupted (Ctrl-C) |
| 6 | frames directory cannot be created | 13 | no frames were produced |
| 7 | frames directory not writable | 14 | frames could not be saved (rename failed) |

## Functions

**`src/frames.c`** (pure logic, no processes):
- `fr_config_default` sets the defaults listed above.
- `fr_build_argv` builds the ffmpeg command line:
  - `-hide_banner -nostdin -loglevel error -n`, then `[-f h264 -framerate F]`, then `-i file:<video>`.
  - The filter is `-vf fps=1000/<ms>[,scale=W:-2]`. In every-n mode it is `select=not(mod(n\,N))` with `-fps_mode passthrough` instead.
  - Output goes to `file:<run>/frame_%06d.<ext>`.
  - The `file:` prefix stops FFmpeg from reading a name like `http:…` or `concat:…` as a protocol.
  - Only numbers from the config go into the filter string.
- `fr_video_stem` and `fr_run_dir_name` produce the output names.
- `fr_check_input` checks the video exists, is a regular file, is non-empty, and can be opened read-only.
- `fr_count_frames` counts non-empty `frame_<digits>.<ext>` files.

**`src/frames_run.c`:** `frames_extract` runs these steps:
1. Check the input.
2. Check the frames directory with `cam_check_dir`, reused from `camera.c`.
3. Create `<run>.part` with `mkdir`.
4. Start ffmpeg with `proc_spawn`; its stderr goes to `ffmpeg.log`.
5. Wait with `proc_wait`: watchdog, then SIGINT, then SIGKILL; Ctrl-C is forwarded.
6. Check the exit status, then count the frames.
7. Rename `<run>.part` to `<run>`.

**`src/frames_main.c`:** the CLI. It takes several videos and prints one line per video plus a summary.

## Limits

- Extracting frames proves nothing about birds. It only makes images that later slices can test on.
- A frame from compressed video carries H.264 artefacts. The OV5647 at 1296×972 with a fixed
  lens shows small or distant birds as only a few pixels, and downscaling to 640 px halves that again.
  Use `--width=0` when small targets matter.
