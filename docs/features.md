# Visual features of extracted frames (Phase 8, slice 2)

`build/crop_features` reads frames from `crop_frames` (binary PPM) and computes
pixel-level features that *might* help separate a bird from the background.
This is **measurement only**:
- There is no bird/not-bird decision, and no pretrained, downloaded or hosted model.
- There is no Python, and no link to the camera or sensors.
- A later slice has to show, on labelled frames, which (if any) of these numbers actually separate birds.

## Why it is built this way on a Pi 3B
- **No image libraries.** The Pi has no libjpeg, libpng or OpenCV headers. PPM (P6) is read by a
  ~60-line loader in `src/imgfeat.c`. It accepts only P6 with maxval 255 and `#` comments, sizes 1–4096, and
  requires the exact pixel byte count; anything else is rejected with a specific status.
- **Cheap, integer-friendly passes over 640×480 = 307 200 pixels.** Measured: 107–158 ms per frame
  in Otsu or Sauvola mode, and 64–119 ms with KNN. These times include loading 921 615 bytes from the SD card.
- **Memory:**
  - One allocation for the pixels.
  - One workspace per frame: luma, mask, labels and union-find; plus integral images in Sauvola mode.
  - The KNN model (20 × 307 200 B ≈ 6.1 MB) is allocated once.
  - Everything is freed on every path, which the unit test checks with `mallinfo2()`.
- The source is `imgfeat.*`, not `features.*`: with `-Isrc`, a `src/features.h` would hide
  glibc's own `<features.h>` and break every system header.

## The features: what they measure, why they might help, and their limits

**Luma.** Y = (77R + 150G + 29B) >> 8, from 0 to 255.

| Feature | Measures | Might help because | Limits |
|---|---|---|---|
| **Brightness/contrast**: mean, stddev, min, max, p05/p50/p95 of Y; dark fraction (Y<16), bright fraction (Y>239) | Exposure and global contrast | It is a **quality gate**. A blank, very dark or blown-out frame makes every other feature meaningless. Our indoor test frames: mean 21–29, dark fraction 37–57 %, so they are badly under-exposed | Says nothing about birds directly |
| **Colour**: mean R, G, B; mean HSV saturation; colourful fraction (S>0.2 and V>0.1); 12-bin hue histogram (30° bins: 0 red, 4 green, 8 blue) of the colourful pixels | Which hues dominate, and how grey the scene is | Many crop-pest birds are brown, grey or black (low saturation) against green crops or blue sky. The per-region `mean_sat` compares an object with its surroundings | White balance and lighting shift hue; birds vary; hue is unstable for dark pixels (hence V>0.1) |
| **Edges**: Sobel \|gx\|+\|gy\| on Y (0–2040); mean magnitude; edge fraction (>100) | How much fine structure the frame has | A bird adds compact, strong edges; open sky has almost none | Crop foliage is just as edge-rich; sensor noise in dark frames creates edges |
| **Foreground mask**: Otsu, Sauvola or KNN (see below); `fg_frac` | Which pixels might belong to an object | The input to region finding | Each mode fails differently (below) |
| **Regions**: 8-connected, two-pass union-find; at least `min_area` (30) px; the 8 largest kept | Candidate objects | A bird is one compact region of limited size | It merges touching objects and splits a bird that has a bright patch |
| **Size and shape** per region: area, bbox, centroid, fill (area/bbox), aspect (w/h), perimeter (boundary pixels), compactness 4π·area/perimeter², mean Y and saturation inside | How big and how blob-like each candidate is | Stems are thin (extreme aspect, low fill); shadows are large; a perched bird is compact. Compactness is ≈0.8 for a filled rectangle | Size depends on distance (the HC-SR04 distance could normalise it later). A bird in flight changes shape. Compactness on a pixel grid is approximate and is only meant for *comparing* regions |

## Mask modes and when each fails

| Mode | Rule | Good at | Fails on |
|---|---|---|---|
| `otsu` | One global luma threshold; the smaller side is foreground | A dark bird against bright, even sky | Any brightness gradient or textured scene. On our frames it marks 21–41 % of the image, and the largest region is 54 000–79 000 px |
| `sauvola` (default) | Pixel is foreground if Y < m·(1 + k·(s/128 − 1)) over a 25×25 window, k = 0.3 (computed with integral images) | Uneven lighting; small dark objects (unit test: finds a 20×20 square on a gradient where Otsu splits the gradient) | **Texture and noise.** It only finds objects *darker* than their surroundings, so a bright bird is missed. On our dark, noisy frames it gives 57–99 regions with compactness ≈0.01–0.04 |
| `knn` (`--bg-dir`) | Each pixel keeps N=20 luma samples from frames of the empty scene; foreground if fewer than k=2 samples are within ±20 | **Textured, swaying backgrounds with a fixed camera.** A pixel that alternates between leaf and gap has both values in its samples. Unit test: stripes that alternate between frames are background with 4 samples but foreground against 1 | Needs empty-scene frames first, and a fixed camera. **The model is frozen** (built once, not updated), so it does not follow lighting changes. On real frames: 0.03 % foreground on a frame from the same run, but 46 % on a different recording, where the scene and lighting changed |

## Usage

```sh
./build/crop_features data/frames/<run>/frame_*.ppm                 # Sauvola, one CSV row per frame
./build/crop_features --mask=otsu data/frames/<run>/frame_*.ppm
./build/crop_features --bg-dir=data/frames/<empty-run> data/frames/<bird-run>/frame_*.ppm   # KNN
./build/crop_features --regions --bg-dir=... FRAMES                   # one row per region
```

**Frame rows have 41 columns:**

| Group | Columns |
|---|---|
| Identity | path, status, w, h |
| Brightness | mean_y, sd_y, min_y, p05_y, p50_y, p95_y, max_y, dark_frac, bright_frac |
| Colour | mean_r, mean_g, mean_b, mean_sat, colorful_frac, hue00…hue330 |
| Edges | edge_mean, edge_frac |
| Mask | mask, otsu_t, fg_frac |
| Regions | n_regions, r1_area, r1_aspect, r1_fill, r1_compactness |
| Timing | ms |

**Region rows (`--regions`):** path, mask, rank, area, perimeter, x0, y0, x1, y1, cx, cy, fill, aspect, compactness, mean_y, mean_sat.

**Failures:**
- A bad frame still gets a row, with the status text and empty feature fields, so the column count is always 41.
- The run continues past bad frames.
- The exit status is the last failure's number: 1 args, 2 open, 3 format, 4 size, 5 truncated, 6 no memory, 7 size mismatch.

## API (`src/imgfeat.h`)
- `fx_load_ppm` / `fx_image_free`: load and release a frame. On error `rgb` is NULL.
- `fx_params_default`: the default thresholds and mask settings.
- `fx_bg_init` / `fx_bg_add` / `fx_bg_free`: build and release the KNN background model.
- `fx_compute(img, bg, params, &features)`: fills `fx_features`, with the brightness, colour, edges, mask fraction and up to 8 regions.
