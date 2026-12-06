# Dual VL53L9CX classifier

The trainer reads the preprocessing manifest and uses its train and validation sessions directly. It memory-maps one `.npy` per take and checks for repeated sessions or files across the splits. The input order is A depth, A mask, B depth, B mask. Class indices come from `class_labels` in the manifest.

## Setup and training

Use Python 3.10 or newer. Run from `ai/`.

```bash
python3 -m venv training/.venv
training/.venv/bin/python -m pip install --index-url https://download.pytorch.org/whl/cpu 'torch==2.5.1+cpu'
training/.venv/bin/python -m pip install -r training/requirements.txt
training/.venv/bin/python -B -m training.train --device cpu --epochs 20 \
  --manifest generated/vl53l9_windows/manifest.json --output-dir reports/training/baseline_cpu_20261128
```

For a CUDA environment, install the CUDA PyTorch build into the virtual environment using the official PyTorch installation selector. Use `--device auto` to choose CUDA when available or `--device cpu` to force CPU. The default batch size is 32, with two data workers and four CPU threads. `--batch-size`, `--num-workers`, and `--cpu-threads` allow smaller resource budgets.

Training uses inverse-square-root window-count weights for cross-entropy with 0.05 label smoothing. AdamW uses weight decay of `1e-4`, cosine learning-rate decay reaches `1e-5` after the final epoch, and BatchNorm momentum is 0.05. Each augmentation applies one horizontal flip, spatial shift, or temporal index map to both sensors and masks together. Newly exposed spatial borders use the manifest's invalid depth fill and a zero mask. Temporal shifts and dropped pairs repeat edge or preceding pairs. Valid depths receive a shared offset up to ±100 mm across both sensors and all frames, plus individual noise up to ±20 mm, before clipping to the normalized range.

## Regularization and ToF augmentation experiments

`--dropout` defaults to `0.0` and applies before the final linear classifier during training. The evaluation and ONNX graphs use the original classifier path. `--weight-decay` defaults to `1e-4` and configures AdamW.

`--depth-offset-mm` and `--spatial-shift-px` default to 100 and 2. The same offset and translation apply across both sensors and every frame. `--scale-jitter`, `--pixel-dropout`, and `--region-dropout-prob` default to zero. Scaling uses nearest-neighbor sampling with one factor around the midpoint of the calibrated 21-row overlap. With Sensor B shifted right by 3 px, that point maps to A `(43, 22)` and B `(10, 19)` in portrait `(row, column)` coordinates. A joint flip reverses the calibration shift. Each sensor's sampled pixel dropout pattern persists across the window. Region dropout samples a single 2×2 or 3×3 patch on one sensor for 2–6 consecutive frames. Padding and dropout set depth to the manifest's invalid fill and mask to zero.

From the `ai` directory, use the same dataset manifest when comparing separate E1A and E1B runs.

```bash
py=training/.venv/bin/python
manifest=generated/vl53l9_windows_person/manifest.json
"$py" -B -m training.train --manifest "$manifest" --output-dir reports/training/e1a \
  --dropout .25 --weight-decay 1e-3
"$py" -B -m training.train --manifest "$manifest" --output-dir reports/training/e1b \
  --depth-offset-mm 350 --spatial-shift-px 4 --scale-jitter .12 \
  --pixel-dropout .04 --region-dropout-prob .10
"$py" -B -m training.preview_aug --manifest "$manifest" --seed 172
```

The preview writes `reports/training/e1b_aug_preview.png` with three real training windows, the A/B seam, and valid masks. It holds the baseline flip, temporal changes, and depth noise off so original and augmented frames align for inspection. The augmented preview clips geometric padding to the columns supported by both sensors after the calibrated crop. It prints the sampled scale, vertical shift, and horizontal shift for each row. Run metadata records the effective training configuration.

## Cross-subject supervised contrastive training

Enable SupCon with `--supcon-weight 0.25`. The default weight is zero and the default temperature is `0.07`. SupCon automatically enables subject-balanced batches. Use `--subject-balanced-batches` alone to compare balanced sampling with cross-entropy only.

```bash
py=training/.venv/bin/python
"$py" -B -m training.train --manifest generated/vl53l9_windows_person/manifest.json \
  --output-dir reports/training/supcon_cross_subject --supcon-weight .25 --supcon-temp .07
```

At batch size 32 the sampler targets four exercise classes, up to four distinct subjects per class, and two windows per subject. It prefers separate takes, then windows at least one full window apart when the take allows it. Smaller classes use their available subjects and repeat windows only if the class has fewer unique windows than its batch quota. The sampler reshuffles each epoch from the run seed.

The training loss adds weighted SupCon to class-weighted cross-entropy. The projection uses pooled features before classifier dropout. It averages positive log probabilities for anchors with positives, following the multi-positive objective in Eq. 2 with the cross-subject restriction added here. It prefers same-class, different-subject positives, then falls back to same-class windows from another take. Same-take windows are excluded from positives. Every other sample remains in the denominator. [Khosla et al., Supervised Contrastive Learning](https://papers.nips.cc/paper/2020/file/d89a66c7c80a29b1bdbab0f2a1a94af8-Paper.pdf#page=5)

The temporary projection is optimized alongside the classifier during training and excluded from `best.pt` and the ONNX graph. Enabled runs record both loss components in `history.csv` and the effective sampling and projection settings in `run.json`.

## Train on relative-depth windows

Use `--depth-mode relative` with a [relative-depth manifest](../preprocessing/README.md#background-referenced-relative-depth). The trainer reads normalized tensors from disk, uses a 1200 mm normalization span for depth noise, and sets the effective raw depth offset to 0 mm in relative mode. Other augmentation and regularization flags still apply.

```bash
py=training/.venv/bin/python
manifest=generated/vl53l9_windows_relative/manifest.json
"$py" -B -m training.train --depth-mode relative --manifest "$manifest" \
  --output-dir reports/training/relative
"$py" -B -m training.evaluate --checkpoint reports/training/relative/best.pt \
  --manifest "$manifest" --output-dir reports/training/relative_eval
```

The checkpoint records the calibration checksum and foreground settings. Evaluation checks these against the manifest and uses its precomputed validation windows. The exported model accepts `(1,32,4,54,42)`. Pair it with the same manifest and background archive at inference time.

## Motion teacher and knowledge distillation

Train the six-channel teacher and use its checkpoint to train the four-channel student on the same split. A standard 32-frame dual manifest works for both commands. Optionally cache six-channel windows with `preprocessing.build_windows --motion-channels`. The training loader recomputes the teacher's motion from each augmented window so both models see the same frames and masks.

```bash
py=training/.venv/bin/python
manifest=generated/vl53l9_windows_person/manifest.json
"$py" -B -m training.train --manifest "$manifest" --teacher-motion-delta \
  --output-dir reports/training/motion_teacher
"$py" -B -m training.train --manifest "$manifest" \
  --teacher-checkpoint reports/training/motion_teacher/best.pt --kd-alpha .5 --kd-temp 2 \
  --output-dir reports/training/motion_student
```

Use `--depth-mode relative` on both commands if the manifest uses relative depth. Teacher runs save `best.pt`. Student runs save `best.pt` and export `model.onnx` with the ordinary four-channel input. The teacher stays frozen in evaluation mode during distillation. The student mixes weighted cross-entropy and temperature-scaled KL divergence, with defaults of 0.5 for alpha and 2 for temperature. [Hinton et al., Distilling the Knowledge in a Neural Network](https://research.google.com/pubs/archive/44873.pdf#page=2)

## Stitched training and Weight EMA

Build a [masked stitched dataset](../preprocessing/README.md#stitched-windows-with-a-validity-mask), then train from its manifest.

```bash
py=training/.venv/bin/python
manifest=generated/vl53l9_windows_stitched_mask/manifest.json
run=reports/training/stitched_k22_motion6_ema
"$py" -B -m training.train --manifest "$manifest" --output-dir "$run" \
  --motion-stride 6 --ema-decay .99
"$py" -B -m training.evaluate --manifest "$manifest" --checkpoint "$run/best.pt" \
  --output-dir "${run}_eval"
"$py" -B -m training.export --checkpoint "$run/best.pt" --output "${run}_export/model.onnx"
"$py" -B -m training.quantize_onnx --model "$run/model.onnx" --manifest "$manifest"
```

Use `--motion-stride 0` for a two-channel input. A positive stride appends the clipped depth delta after training augmentation. Its warmup and invalid pairs are zero. Valid stationary pairs map to 0.5. Evaluation, export, INT8 calibration, and live replay read the saved configuration. For the geometry above the static input is `(1,32,2,86,39)` or `(1,32,3,86,39)`. Start live capture using `capture_web.server --inference --model "$run/model.onnx" --manifest "$manifest"`.

EMA starts from the initial weights, updates after each optimizer step, and copies the current model buffers, including BatchNorm running statistics. Validation and the selected checkpoint use the EMA model. The exported graph contains the selected weights. `--ema-decay 0` disables EMA.

## Outputs and evaluation

`best.pt` is selected by window-level validation macro-F1. The run directory also contains `history.csv`, `validation_sessions.csv`, `run.json`, `classification_report.json`, `confusion_matrix.png`, `model.onnx`, and `onnx_verification.json`. Smoothed accuracy uses the current and two preceding windows' class probabilities, resetting at each take. Session accuracy gives each take one majority vote over its raw window predictions. Mean class probability breaks ties. Confusion cells contain raw window counts and the color scale shows the fraction of each actual class. Outlined cells mark the lunge and raise comparisons.

```bash
run=reports/training/baseline_cpu_20261128
training/.venv/bin/python -B -m training.evaluate --checkpoint "$run/best.pt" \
  --manifest generated/vl53l9_windows/manifest.json --output-dir "$run/recheck"
training/.venv/bin/python -B -m training.export --checkpoint "$run/best.pt" --output "$run/reexport/model.onnx"
training/.venv/bin/python -B -m unittest discover -s training/tests -v
```

The model uses a shared 2-D frame encoder with pooling for spatial downsampling and Conv2d kernels along time. Frame tiles share a static convolution batch of one. Spatial pooling stops at the tile boundaries. The static opset-17 ONNX accepts one window and outputs class logits. Export checks the ONNX graph and compares it against PyTorch with ONNX Runtime. If ONNX Runtime is absent, ONNX's reference evaluator executes the graph. The exported artifact is FP32 for later INT8 calibration and Neural-ART compilation. The reported MACs count only convolution and linear layers.

## INT8 PTQ and STM32N6 dry run

From the `ai` directory, run:

```bash
training/.venv/bin/python -B -m training.quantize_onnx \
  --model reports/training/multiperson_16cls_stable/model.onnx \
  --manifest generated/vl53l9_windows/manifest.json \
  --cal-samples 320 --calibration-method minmax
```

The pipeline uses unaugmented training windows for class-balanced calibration, then evaluates both ONNX models on every validation window in manifest order. It uses the same causal 3-window and per-session voting metrics as the training evaluator. Accuracy excluding `simple_standing` filters by the actual class. A standing prediction on a non-standing window counts as an error. F1 drops greater than 1.5 percentage points are flagged.

Outputs go into the model's `int8_dryrun/` folder. For a repeat run or an alternate `entropy` or `percentile` calibration, pass a fresh subfolder with `--output-dir`. The pipeline reports the exact sampled windows and locates the project's ST Edge AI 4.1 binary or one on PATH. Use `--stedgeai` to specify a binary explicitly.

`quantization_report.json` contains the accuracy and logit comparison. `stedgeai_report.json` combines the compiler's epoch, layer and memory reports with notes on the remaining host operations. Raw tool reports and generated C are in `analyze/` and `generated_c/`, respectively.
