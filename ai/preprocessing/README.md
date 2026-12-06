# Dual VL53L9CX preprocessing

Run from the `ai` directory with Python 3.10 or newer. Loading, QA and tensor export use NumPy. Rendering also uses Pillow.

```bash
python3 -m pip install numpy pillow
python3 -B -m preprocessing.validate_sessions
```

Use `--raw-root` to select another dataset and repeat `--session ID` to check specific takes. The table reports valid-pixel percentages over all raw frames per sensor. Legacy takes record frame CRC errors but lack fragment and status CRC counters. The validator marks these as legacy and checks all recorded counters.

## Export tensors or a preview

```bash
session=datasets/archived_sessions/person_1/overlap_check/20261127_172206_person_1_overlap_check
python3 -B -m preprocessing.preprocess render "$session" reports/overlap_check.png
python3 -B -m preprocessing.preprocess render "$session" reports/overlap_check.gif
python3 -B -m preprocessing.preprocess export "$session" generated/overlap_check.npz
python3 -B -m preprocessing.preprocess calibrate "$session"
```

The PNG samples 12 pairs across the take. The GIF uses paired timestamps for its timing. Use `--frames` to limit either preview.

Exported arrays use clockwise portrait rotation. At output row `y` and column `x`, the source pixel is `raw[41 - x, y]`. Pairing selects the closest available cross-sensor timestamps first, consumes each frame once, and accepts skews up to and including 50,000 µs. The paired sequence is ordered by timestamp midpoint. The NPZ includes both raw frame indices, midpoint timestamps and absolute skews alongside the tensors.

The default `dual` tensor is float32 `(T, 4, 54, 42)` in order `A_depth_norm`, `A_valid_mask`, `B_depth_norm`, `B_valid_mask`. `--depth-only` selects two depth channels. The normalized `stitched` tensor is float32 `(T, 108 - k, 42 - |dx|)`. Sensor A sits above B. A's last `k` rows overlap B's first `k` rows. An overlap of zero joins the frames directly.

Hard seam (`seam_cut`) uses A for the first `k // 2` overlap rows and B for the rest. Depth-gated blend (`depth_gated_blend`) blends linearly in millimetres when two valid depths differ by at most 250 mm. For larger differences it keeps the closer depth. A single valid depth passes through in either mode.

`render`, `export`, and stitched `build_windows` use the recorded overlap, shift, and blend mode. Missing values default to 28, +3, and `seam_cut`, producing an 80 × 39 stitch. Use `--overlap-rows-px` (`--overlap`), `--sensor-b-dx-px` (`--dx`), and `--blend-mode` to override them independently. The browser saves the selected values when a recording starts.

`calibrate` scores background-subtracted foreground masks over `k=0..40` and `dx=-8..8`. Candidates with an empty overlap or foreground union have no IoU score. The command prints the best scored candidate and uses the closest idle take from the same person and source by default. Pass `--background-session` to choose a specific idle take.

Depth of 0 or at least 12000 mm is invalid. Valid depth is clamped to 300–3000 mm and scaled linearly to 0–1. `--invalid-fill {0,1}` selects the value for invalid pixels. With `--subtract-background`, the closest separate `idle_background` session by start time from the same person and capture source supplies a per-pixel median. Only pixels at least 75 mm nearer than the reference remain valid where the reference is known. `--background-threshold-mm` sets this distance.

## Build training windows

```bash
python3 -B -m preprocessing.build_windows --output generated/vl53l9_windows \
    --window-frames 24 --stride-frames 6
```

The default `--split-mode session` assigns whole takes to train or validation using a seeded per-class split, puts singleton classes in train, and excludes `overlap_check` and takes without a full valid window. The output contains one `.npy` per session with shape `(windows, frames, channels, rows, columns)` for the dual representation. Load it with `np.load(path, mmap_mode="r")`. With optional `--representation stitched`, the depth-only output has shape `(windows, frames, 108 - k, 42 - |dx|)`. The manifest records the effective geometry for each stitched session. Override both fields to use a uniform tensor shape across sessions.

For a held-out-person evaluation, list the validation people and use a fresh output directory.

```bash
python3 -B -m preprocessing.build_windows --output generated/vl53l9_windows_person \
    --window-frames 32 --stride-frames 8 --split-mode person --val-persons person_9 person_10
```

Person mode keeps all eligible exercise takes for each subject in one split. It also keeps `idle_background` takes with their assigned person when both splits have at least one. If all eligible idle takes are on one side, it moves one take selected by `--seed` to the other. The builder requires at least two eligible idle takes and checks that every class with an eligible take is present in both splits before writing any windows. `--val-fraction` controls session mode.

Use `--exclude-classes CLASS [CLASS ...]` to remove named exercises before assigning splits, generating windows, and numbering labels. The manifest lists the effective exclusions, including `overlap_check`, under `excluded_classes` and records skipped takes under `excluded`. Excluding `idle_background` from training classes still allows its recordings to supply relative-depth calibration.

`manifest.json` includes the session paths and their split, label indices, window starts, per-class counts, normalization settings, excluded takes, `split_mode`, and `val_persons`. If background subtraction is enabled, references stay within the same split. A take with no eligible reference uses its normal depth tensor and shows `null` for `background_session`.

## Background-referenced relative depth

Absolute normalization remains the default. Build relative windows in a separate directory.

```bash
training/.venv/bin/python -B -m preprocessing.build_windows \
  --depth-mode relative --stride-frames 8 --delta-mm 150 --min-fg-fraction .03 \
  --split-mode person --val-persons person_9 person_10 \
  --output generated/vl53l9_windows_relative
```

Relative mode uses 32-frame dual windows with both validity masks and zero invalid fill. It pools valid raw frames from QA-valid `idle_background` takes, including takes shorter than 32 frames and empty-room takes assigned to validation. Each date has a per-sensor portrait median and valid mask. Dates come from the first eight digits of each take folder. Dates without a map use the median of all idle frames. Keep the checksum-pinned `background_ref.npz` beside the manifest. Its `dates`, `depth_mm`, and `valid_mask` arrays use global-first order, with sensor A before B in each `(2,54,42)` map.

A valid return counts as foreground where the background is unknown or the return is more than `--delta-mm` nearer. If foreground occupancy among valid pixels reaches `--min-fg-fraction`, use the mean foreground depth across both cameras and the full window. Use 2600 mm otherwise. Every valid pixel is encoded as the reference minus raw depth and mapped from ±600 mm to 0–1. Segmentation only selects the samples for the reference mean. The model channels keep the original return-valid masks.

The live buffer selects the local calendar date on each reset, using the global map if needed. For historical replay, call `RealtimeWindowBuffer.from_manifest(path, capture_date="YYYYMMDD")` with the take's date. Start the capture server with both the relative model and its matching manifest.

```bash
capture_web/.venv/bin/python -B -m capture_web.server --inference \
  --model reports/training/relative/model.onnx \
  --manifest generated/vl53l9_windows_relative/manifest.json
```

## Motion channels for the teacher

Use `--motion-channels` on `preprocessing.build_windows` to cache six-channel, 32-frame dual windows. The first four channels retain their original depth and mask order. The last two are `A_motion_delta` and `B_motion_delta`. Each signed difference is computed on normalized depths, clipped to ±0.25, then mapped to 0–1. Frame zero and invalid pairs are zero. Valid stationary pairs are 0.5. The range corresponds to ±675 mm in default absolute mode and ±300 mm in relative mode.

The standard reader and live inference use the first four channels. The teacher can also derive the motion channels from a standard four-channel dataset. See the [training commands](../training/README.md#motion-teacher-and-knowledge-distillation).

## Stitched windows with a validity mask

Use a fixed stitch geometry for the entire masked training dataset.

```bash
training/.venv/bin/python -B -m preprocessing.build_windows \
  --representation stitched_mask --window-frames 32 --stride-frames 8 \
  --overlap-rows-px 22 --sensor-b-dx-px 3 --blend-mode depth_gated_blend \
  --split-mode person --val-persons person_9 person_10 \
  --output generated/vl53l9_windows_stitched_mask
```

This writes float32 `(windows, 32, 2, 86, 39)` tensors with depth and validity channels. The manifest records `window_shape` and the effective geometry. The same fixed geometry applies to every take. Both `depth_gated_blend` and `seam_cut` are available. See the separate [stitched training commands](../training/README.md#stitched-training-and-weight-ema) for the optional motion channel. Live inference uses the exported ONNX model's recorded motion stride and checks its geometry against the manifest.

## Tests

Point `VL53_RAW_SESSIONS` to the directory containing the November 27 idle and overlap test recordings.

```bash
VL53_RAW_SESSIONS="$PWD/datasets/archived_sessions" python3 -B -m unittest discover -s preprocessing/tests -v
```

## Live PC inference

From `ai/`:

```bash
capture_web/.venv/bin/python -m pip install -r capture_web/requirements.txt
capture_web/.venv/bin/python -B -m capture_web.server --inference --provider auto
capture_web/.venv/bin/python -B -m capture_web.server --mock --inference --provider cpu
```

Run one server at a time and open `http://127.0.0.1:8000/`. Close other UDP viewers before running with the board. Use `--port` for a different HTTP port or `--dataset-root` to save mock takes separately. Override the default stable FP32 model and window manifest with `--model` and `--manifest`. With a CUDA-enabled ONNX Runtime installation, `--provider auto` and `--provider cuda` try CUDA first and fall back to CPU. The browser shows the provider in use.

Live inference uses the same clockwise transform, clipping, and masks as the offline dataset. The online matcher uses 100 ms of device-timestamp lookahead with the default 50 ms skew limit. A packet arriving beyond that horizon can change which pairs the offline builder would have selected. The live window fills with 32 pairs and then emits every eight pairs, about every 0.56 seconds at 14.3 FPS. The worker averages the last three inferred windows' probabilities. Starting or stopping a take clears both histories and any pending prediction.
