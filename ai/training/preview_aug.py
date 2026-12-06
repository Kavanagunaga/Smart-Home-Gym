"""Render original and E1B-augmented training windows for visual inspection."""

import argparse
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import ListedColormap
import numpy as np
import torch

from .data import (
    DEFAULT_MANIFEST, DEFAULT_REPORT_DIR, OVERLAP_ROWS, SEAM_CENTER_ROWS, SENSOR_B_DX, DepthAugment, WindowManifest,
)

PREVIEW_CLASSES = ("squat", "forward_lunge", "lateral_raise")


def stack_sensors(window, frames, spatial=None, invalid_fill=0):
    """Cut the overlap at the waist using the shared calibrated horizontal support."""
    a, b = SEAM_CENTER_ROWS
    width = window.shape[-1]
    shift = SENSOR_B_DX if spatial is None else spatial.sensor_b_dx
    overlap_width = width - abs(shift)
    start_a, start_b = max(0, shift), max(0, -shift)
    cols_a = slice(start_a, start_a + overlap_width)
    cols_b = slice(start_b, start_b + overlap_width)
    selected = window[list(frames)].numpy()
    stacked = np.concatenate((selected[:, :2, :a, cols_a], selected[:, 2:, b:, cols_b]), axis=-2)
    if spatial is not None:
        # The same native border columns map to different positions after calibration.
        _, supported = spatial.horizontal_sources(width)
        outside = ~(supported[cols_a] & supported[cols_b]).numpy()
        stacked[:, 0, :, outside] = invalid_fill
        stacked[:, 1, :, outside] = 0
    return stacked


def montage(planes):
    height, width = planes.shape[-2:]
    tiles = np.full((height, len(planes) * (width + 2) - 2), np.nan, dtype=np.float32)
    for index, plane in enumerate(planes):
        offset = index * (width + 2)
        tiles[:, offset:offset + width] = plane
    return tiles


def render_preview(manifest, output, seed):
    data = WindowManifest.load(manifest)
    if data.stitched_input is not None:
        raise ValueError("the dual-sensor E1B preview requires a dual manifest")
    if data.frames != 32:
        raise ValueError("the E1B preview expects a 32-frame training manifest")
    train_files = data.splits["train"]
    if len(train_files) < 3:
        raise ValueError("the E1B preview needs at least three training takes")
    # Prefer full-body exercises and use other takes if the manifest lacks them.
    preferred = [next((file for file in train_files if data.classes[file.label] == label), None)
                 for label in PREVIEW_CLASSES]
    examples = tuple(dict.fromkeys(tuple(file for file in preferred if file is not None) + train_files))[:3]
    # Keep frame indices and the direction of the calibrated X shift consistent in the comparison.
    augment = DepthAugment(data.depth_span_mm, data.invalid_fill, flip_p=0, jitter_mm=0,
                           max_temporal_shift=0, frame_dropout=0,
                           depth_offset_mm=350.0 if data.depth_mode == "absolute" else 0.0,
                           max_shift_px=4, scale_jitter=.12, pixel_dropout=.04, region_dropout_prob=.10)
    frames = (0, 15, 31)
    padding_color = "#171d26"
    depth_colors = plt.colormaps["viridis"].with_extremes(bad=padding_color)
    mask_colors = ListedColormap(["#28313c", "#e6f4ee"]).with_extremes(bad=padding_color)
    fig, axes = plt.subplots(3, 4, figsize=(14, 9), layout="constrained")
    fig.suptitle("Dual ToF augmentation preview · E1B", fontsize=17, fontweight="bold")
    fig.supxlabel(f"Sensor A above Sensor B · {OVERLAP_ROWS}-row overlap · dashed line marks the waist", fontsize=10)
    for ax, title in zip(axes[0], ("Original depth", "E1B depth", "Original valid mask", "E1B valid mask")):
        ax.set_title(title, fontsize=12, fontweight="bold")
    rows = []
    for index, (row, file) in enumerate(zip(axes, examples)):
        windows = np.load(file.path, mmap_mode="r", allow_pickle=False)
        original = torch.from_numpy(windows[len(windows) // 2, :, :4].copy())
        changed, spatial = augment.apply(original, torch.Generator().manual_seed(seed + index))
        stacks = [stack_sensors(original, frames), stack_sensors(changed, frames, spatial, data.invalid_fill)]
        rows.append((file, spatial))
        depth = [np.where(take[:, 1] == 1, take[:, 0], np.nan) for take in stacks]
        masks = [take[:, 1] for take in stacks]
        for ax, planes, colors in zip(row, depth + masks, (depth_colors, depth_colors, mask_colors, mask_colors)):
            image = ax.imshow(montage(planes), cmap=colors, interpolation="nearest", vmin=0, vmax=1)
            ax.axhline(SEAM_CENTER_ROWS[0] - .5, color="#e6f4ee", lw=.65, ls=(0, (3, 3)), alpha=.8)
            width = planes.shape[-1]
            ax.set_xticks([i * (width + 2) + (width - 1) / 2 for i in range(len(frames))],
                          labels=[f"Frame {frame + 1}" for frame in frames], fontsize=8)
            ax.tick_params(length=0)
            ax.set_yticks([])
            if colors is depth_colors:
                depth_image = image
        label = data.classes[file.label].replace("_", " ").capitalize()
        person = file.session.split("/")[0]
        row[0].set_ylabel(f"{label}\n{person}", fontsize=10)
    fig.colorbar(depth_image, ax=axes[:, :2], location="bottom", shrink=.65, pad=.02,
                 label="Normalized depth · blank pixels are invalid")
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(output, dpi=155)
    plt.close(fig)
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--output", type=Path, default=DEFAULT_REPORT_DIR / "e1b_aug_preview.png")
    parser.add_argument("--seed", type=int, default=42)
    args = parser.parse_args()
    torch.set_num_threads(2)
    try:
        rows = render_preview(args.manifest, args.output, args.seed)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")
    print(args.output.resolve())
    for row, (file, spatial) in enumerate(rows, start=1):
        print(f"Row {row} · {file.session} · window {file.windows // 2}"
              f" · scale={spatial.scale:.8f} dy={spatial.dy:+d} dx={spatial.dx:+d}")


if __name__ == "__main__":
    main()
