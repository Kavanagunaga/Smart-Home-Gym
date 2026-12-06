"""Build aligned depth tensors and render stitched depth to PNG or GIF."""

import argparse
from dataclasses import asdict, dataclass
import json
from pathlib import Path
import warnings

import numpy as np

from .align import (
    MAX_OVERLAP_ROWS, MAX_SENSOR_B_DX, OVERLAP_ROWS, PORTRAIT_SHAPE, SENSOR_B_DX, STITCH_BLEND_MODES,
    StitchGeometry, portrait,
)
from .validate_sessions import INVALID_DEPTH_MM, load_session, scan_sessions, valid_depth

STITCH_TOP_SENSOR = "sensor_a"
DEPTH_BLEND_GATE_MM = 250
VIRIDIS = ("440154", "482878", "3e4989", "31688e", "26828e", "1f9e89", "35b779",
           "6ece58", "b5de2b", "fde725")


@dataclass(frozen=True)
class DepthConfig:
    min_mm: int = 300
    max_mm: int = 3000
    invalid_fill: int = 0
    include_masks: bool = True
    background_threshold_mm: float = 75.0

    def __post_init__(self):
        if not 0 <= self.min_mm < self.max_mm <= INVALID_DEPTH_MM:
            raise ValueError("depth range must satisfy 0 <= min_mm < max_mm <= 12000")
        if self.invalid_fill not in (0, 1):
            raise ValueError("invalid_fill must be 0 or 1")
        if not np.isfinite(self.background_threshold_mm) or self.background_threshold_mm <= 0:
            raise ValueError("background threshold must be finite and positive")

    @property
    def channels(self):
        if self.include_masks:
            return ["A_depth_norm", "A_valid_mask", "B_depth_norm", "B_valid_mask"]
        return ["A_depth_norm", "B_depth_norm"]

    def as_manifest(self):
        return {**asdict(self), "invalid_depth_mm": INVALID_DEPTH_MM,
                "output_dtype": "float32", "channels": self.channels}


def background_reference(depth):
    """Return per-pixel median depths, with NaN where the background is unknown."""
    values = np.where(valid_depth(depth), depth, np.float32(np.nan))
    if len(values) == 0:
        return np.full(values.shape[1:], np.nan, dtype=np.float32)
    with warnings.catch_warnings():
        warnings.filterwarnings("ignore", message="All-NaN slice encountered", category=RuntimeWarning)
        return np.nanmedian(values, axis=0)


def nearest_background(target, candidates):
    """Choose the closest idle take in wall time from the same person and source."""
    return min(
        (item for item in candidates if item.exercise == "idle_background" and item.person == target.person
         and item.source == target.source and item.path != target.path),
        key=lambda item: (abs(item.started_at - target.started_at), item.started_at, str(item.path)),
        default=None,
    )


def _foreground_mask(depth, config, background):
    valid = valid_depth(depth)
    if background is not None:
        valid &= ~np.isfinite(background) | (background - depth >= config.background_threshold_mm)
    return valid


def preprocess_depth(depth, config=DepthConfig(), background=None):
    """Normalize usable depth and return a boolean validity mask."""
    mask = _foreground_mask(depth, config, background)
    values = np.clip(depth.astype(np.float32), config.min_mm, config.max_mm)
    values -= config.min_mm
    values /= config.max_mm - config.min_mm
    values[~mask] = config.invalid_fill
    return values, mask


def dual_tensor(a_depth, b_depth, config=DepthConfig(), backgrounds=(None, None)):
    """Build float32 (T, C, H, W) with A channels first, preserving sensor rays."""
    a, valid_a = preprocess_depth(a_depth, config, backgrounds[0])
    b, valid_b = preprocess_depth(b_depth, config, backgrounds[1])
    return np.stack((a, valid_a, b, valid_b) if config.include_masks else (a, b), axis=1)


def _crop_to_common_columns(a, b, geometry):
    if a.ndim != 3 or a.shape != b.shape or a.shape[1:] != PORTRAIT_SHAPE:
        raise ValueError(f"expected aligned A and B arrays of shape (T, {PORTRAIT_SHAPE[0]}, {PORTRAIT_SHAPE[1]})")
    sensor_b_dx = geometry.sensor_b_dx_px
    width = a.shape[2] - abs(sensor_b_dx)
    a_start, b_start = max(0, sensor_b_dx), max(0, -sensor_b_dx)
    return a[:, :, a_start:a_start + width], b[:, :, b_start:b_start + width]


def foreground_overlap_iou(a_mask, b_mask, overlap_rows=OVERLAP_ROWS, sensor_b_dx=SENSOR_B_DX):
    """Compute pooled mask IoU across the paired A-bottom and B-top overlap."""
    a, b = _crop_to_common_columns(a_mask, b_mask, StitchGeometry(overlap_rows, sensor_b_dx))
    start = PORTRAIT_SHAPE[0] - overlap_rows
    a_seam, b_seam = a[:, start:].astype(bool, copy=False), b[:, :overlap_rows].astype(bool, copy=False)
    union = np.count_nonzero(a_seam | b_seam)
    return np.count_nonzero(a_seam & b_seam) / union if union else None


def search_overlap(a_mask, b_mask):
    """Score the full calibration grid. Empty overlaps have no IoU score."""
    return {(k, dx): foreground_overlap_iou(a_mask, b_mask, k, dx)
            for k in range(MAX_OVERLAP_ROWS + 1) for dx in range(-8, 9)}


def _compose_overlap(a, b, mode):
    """Compose overlapping depth samples with valid-sensor fallback in either mode."""
    overlap = a.shape[1]
    if mode == "seam_cut":
        take_a = np.arange(overlap)[None, :, None] < overlap // 2
        composed = np.where(take_a, a, b)
    else:
        weight = (np.array([0.5], dtype=np.float32) if overlap == 1
                  else np.linspace(0, 1, overlap, dtype=np.float32))[None, :, None]
        blend = a * (1 - weight) + b * weight
        composed = np.where(np.abs(a - b) <= DEPTH_BLEND_GATE_MM, blend, np.minimum(a, b))
    a_valid, b_valid = valid_depth(a), valid_depth(b)
    return np.where(a_valid & b_valid, composed, np.where(a_valid, a, np.where(b_valid, b, INVALID_DEPTH_MM)))


def stitched_depth(a_depth, b_depth, overlap_rows=OVERLAP_ROWS, sensor_b_dx=SENSOR_B_DX, *, blend_mode="seam_cut"):
    """Stack A above B in portrait coordinates and compose the overlap in mm."""
    geometry = StitchGeometry(overlap_rows, sensor_b_dx, blend_mode)
    a, b = _crop_to_common_columns(a_depth, b_depth, geometry)
    a, b = a.astype(np.float32), b.astype(np.float32)
    start = PORTRAIT_SHAPE[0] - overlap_rows
    seam = _compose_overlap(a[:, start:], b[:, :overlap_rows], blend_mode)
    stitched = np.concatenate((a[:, :start], seam, b[:, overlap_rows:]), axis=1)
    return np.where(valid_depth(stitched), stitched, np.float32(INVALID_DEPTH_MM))


def stitched_tensor(a_depth, b_depth, config=DepthConfig(), backgrounds=(None, None), *,
                    geometry=StitchGeometry(), with_mask=False):
    """Build a normalized stitched tensor of shape (T, 108 - k, 42 - abs(dx))."""
    if any(background is not None for background in backgrounds):
        a_depth = np.where(_foreground_mask(a_depth, config, backgrounds[0]), a_depth, INVALID_DEPTH_MM)
        b_depth = np.where(_foreground_mask(b_depth, config, backgrounds[1]), b_depth, INVALID_DEPTH_MM)
    depth = stitched_depth(a_depth, b_depth, geometry.overlap_rows_px, geometry.sensor_b_dx_px,
                           blend_mode=geometry.stitch_blend_mode)
    values, valid = preprocess_depth(depth, config)
    return np.stack((values, valid), axis=1) if with_mask else values


def session_backgrounds(path):
    """Build independent references from all valid raw samples in an idle session."""
    ref = load_session(path)
    return background_reference(portrait(ref.a_depth)), background_reference(portrait(ref.b_depth))


def _select_background(info, path):
    if path is not None:
        reference = nearest_background(info, [load_session(path).info])
        if reference is None:
            raise ValueError("background-session must be a separate idle take from the same person and source")
        return reference

    candidates = []
    for path in scan_sessions(info.path.parents[2]):
        if path.parent.name != "idle_background" or path.parent.parent.name != info.person:
            continue
        try:
            candidates.append(load_session(path).info)
        except ValueError:
            continue
    reference = nearest_background(info, candidates)
    if reference is None:
        raise ValueError("no valid idle background reference from the same person and source")
    return reference


def export_session(session, output, config=DepthConfig(), representation="both", backgrounds=(None, None),
                   *, geometry=None):
    """Save paired tensors plus source indices and timestamp/skew provenance to NPZ."""
    if representation not in ("both", "dual", "stitched"):
        raise ValueError("representation must be dual, stitched or both")
    a, b = session.aligned_depth()
    arrays = {
        "a_indices": session.pairs.a_indices, "b_indices": session.pairs.b_indices,
        "timestamps_us": session.pairs.timestamps_us, "skew_us": session.pairs.skew_us,
    }
    if representation in ("both", "dual"):
        arrays["dual"] = dual_tensor(a, b, config, backgrounds)
    if representation in ("both", "stitched"):
        arrays["stitched"] = stitched_tensor(a, b, config, backgrounds, geometry=geometry or session.info.geometry)
    output = Path(output)
    if output.suffix.lower() != ".npz":
        raise ValueError("tensor output must end in .npz")
    output.parent.mkdir(parents=True, exist_ok=True)
    with output.open("xb") as file:
        np.savez_compressed(file, **arrays)


def _palette():
    stops = np.array([bytes.fromhex(color) for color in VIRIDIS], dtype="S3").view(np.uint8).reshape(-1, 3)
    positions = np.linspace(0, len(stops) - 1, 256)
    channels = [np.interp(positions, np.arange(len(stops)), column) for column in stops.T]
    return np.floor(np.stack(channels, axis=1) + 0.5).astype(np.uint8)


def render_session(session, output, frames=None, scale=4, *, geometry=None):
    """Render evenly sampled depth, annotating the overlap and each pair's skew."""
    from PIL import Image, ImageDraw

    output = Path(output)
    ext = output.suffix.lower()
    if ext not in (".png", ".gif"):
        raise ValueError("preview output must end in .png or .gif")
    count = len(session.pairs.a_indices)
    frames = (12 if ext == ".png" else count) if frames is None else frames
    if not count or frames < 1 or scale < 1:
        raise ValueError("rendering requires timestamp pairs and positive frame and scale values")
    selected = np.linspace(0, count - 1, min(frames, count), dtype=np.intp)
    pairs = session.pairs
    geometry = geometry or session.info.geometry
    overlap, dx = geometry.overlap_rows_px, geometry.sensor_b_dx_px
    mode = geometry.stitch_blend_mode
    depth = stitched_depth(portrait(session.a_depth[pairs.a_indices[selected]]),
                           portrait(session.b_depth[pairs.b_indices[selected]]), overlap, dx, blend_mode=mode)
    palette = _palette()
    width = depth.shape[-1] * scale
    height = depth.shape[-2] * scale
    seam_y = (PORTRAIT_SHAPE[0] - overlap + overlap // 2) * scale if mode == "seam_cut" else height // 2
    config = DepthConfig()

    tiles = []
    for index, data in zip(selected, depth):
        normalized, valid = preprocess_depth(data, config)
        rgb = palette[np.floor(normalized * 255 + .5).astype(np.uint8)]
        rgb[~valid] = (255, 116, 170)
        tile = Image.new("RGB", (width, height + 21), "#172226")
        nearest = getattr(Image, "Resampling", Image).NEAREST
        tile.paste(Image.fromarray(rgb).resize((width, height), nearest))
        draw = ImageDraw.Draw(tile)
        for x in range(1, width, 10):
            end = min(x + 4, width - 1)
            draw.line((x, seam_y + 1, end, seam_y + 1), fill="#263439")
            draw.line((x, seam_y, end, seam_y), fill="#d5e5dd")
        elapsed = (int(pairs.timestamps_us[index]) - int(pairs.timestamps_us[0])) / 1e6
        draw.text((4, height + 5), f"{elapsed:.2f}s  skew {pairs.skew_us[index] / 1000:.1f}ms",
                  fill="#eef6f0")
        tiles.append(tile)

    output.parent.mkdir(parents=True, exist_ok=True)
    if ext == ".gif":
        times = [int(pairs.timestamps_us[index]) for index in selected]
        durations = [max(20, round((next_ts - ts) / 1000)) for ts, next_ts in zip(times, times[1:])]
        durations.append(durations[-1] if durations else 100)
        tiles[0].save(output, save_all=True, append_images=tiles[1:], loop=0, duration=durations)
        return

    columns = min(6, len(tiles))
    rows = (len(tiles) + columns - 1) // columns
    gap, header = 12, 70
    tile_height = tiles[0].height
    sheet_width = columns * width + (columns + 1) * gap
    sheet = Image.new("RGB", (max(sheet_width, 512), header + rows * (tile_height + gap)), "#101719")
    draw = ImageDraw.Draw(sheet)
    draw.text((gap, 10), session.info.path.name, fill="#eef6f0")
    draw.text((gap, 27), f"Sensor A above B | k={overlap} | B dx={dx:+d} px | {mode}",
              fill="#adc2c3")
    legend = Image.fromarray(np.broadcast_to(palette, (8, 256, 3)))
    sheet.paste(legend, (gap + 45, 45))
    draw.text((gap, 44), "300 mm", fill="#adc2c3")
    draw.text((gap + 309, 44), "3000 mm", fill="#adc2c3")
    draw.rectangle((gap + 367, 45, gap + 375, 53), fill="#ff74aa")
    draw.text((gap + 381, 44), "invalid", fill="#adc2c3")
    for i, tile in enumerate(tiles):
        row, col = divmod(i, columns)
        sheet.paste(tile, (gap + col * (width + gap), header + row * (tile_height + gap)))
    sheet.save(output)


def add_stitch_arguments(parser):
    parser.add_argument("--overlap-rows-px", "--overlap", type=int, choices=range(MAX_OVERLAP_ROWS + 1),
                        metavar=f"0..{MAX_OVERLAP_ROWS}", help="Override the recorded vertical overlap.")
    parser.add_argument("--sensor-b-dx-px", "--dx", type=int, choices=range(-MAX_SENSOR_B_DX, MAX_SENSOR_B_DX + 1),
                        metavar=f"{-MAX_SENSOR_B_DX}..{MAX_SENSOR_B_DX}", help="Override the recorded Sensor B X shift.")
    parser.add_argument("--blend-mode", choices=STITCH_BLEND_MODES,
                        help="Override the recorded overlap blend mode. Legacy takes use seam_cut.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    render = commands.add_parser("render", help="Render a PNG contact sheet or animated GIF.")
    export = commands.add_parser("export", help="Export a session as dual and/or stitched NPZ tensors.")
    for command in (render, export):
        command.add_argument("session", type=Path, help="Directory containing frames.npz and metadata.json.")
        command.add_argument("output", type=Path)
        add_stitch_arguments(command)
    render.add_argument("--frames", type=int, help="Number of samples. Defaults to 12 for PNG or all for GIF.")
    render.add_argument("--scale", type=int, default=4)
    export.add_argument("--representation", choices=("both", "dual", "stitched"), default="both")
    export.add_argument("--depth-only", action="store_true")
    export.add_argument("--invalid-fill", type=int, choices=(0, 1), default=0)
    background = export.add_mutually_exclusive_group()
    background.add_argument("--subtract-background", action="store_true", help="Use the closest valid idle take.")
    background.add_argument("--background-session", type=Path, help="Use an explicit reference idle take.")
    export.add_argument("--background-threshold-mm", type=float, default=75)
    calibrate = commands.add_parser("calibrate", help="Search overlap and shift using background-subtracted masks.")
    calibrate.add_argument("session", type=Path)
    calibrate.add_argument("--background-session", type=Path, help="Reference idle take. Defaults to the closest valid take.")
    calibrate.add_argument("--background-threshold-mm", type=float, default=75)
    args = parser.parse_args()
    try:
        session = load_session(args.session)
        if args.command == "calibrate":
            config = DepthConfig(background_threshold_mm=args.background_threshold_mm)
            reference = _select_background(session.info, args.background_session)
            masks = [_foreground_mask(depth, config, background)
                     for depth, background in zip(session.aligned_depth(), session_backgrounds(reference.path))]
            scores = search_overlap(*masks)
            valid = [(score, k, dx) for (k, dx), score in scores.items() if score is not None]
            if not valid:
                raise ValueError("no comparable foreground in the calibration grid")
            score, k, dx = max(valid, key=lambda item: (item[0], item[1], -abs(item[2])))
            print(json.dumps({"overlap_rows_px": k, "sensor_b_dx_px": dx, "foreground_iou": score,
                              "candidate_count": len(scores), "background_session": str(reference.path)}, indent=2))
            return

        geometry = session.info.geometry.with_overrides(args.overlap_rows_px, args.sensor_b_dx_px, args.blend_mode)
        if args.command == "render":
            render_session(session, args.output, args.frames, args.scale, geometry=geometry)
        else:
            config = DepthConfig(invalid_fill=args.invalid_fill, include_masks=not args.depth_only,
                                 background_threshold_mm=args.background_threshold_mm)
            backgrounds = (None, None)
            if args.background_session or args.subtract_background:
                reference = _select_background(session.info, args.background_session)
                backgrounds = session_backgrounds(reference.path)
            export_session(session, args.output, config, args.representation, backgrounds, geometry=geometry)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")
    print(args.output.resolve())


if __name__ == "__main__":
    main()
