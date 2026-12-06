"""Export fixed-size training windows with a deterministic session- or person-level split."""

import argparse
from collections import Counter, defaultdict
from dataclasses import asdict, dataclass
from functools import partial
import json
from pathlib import Path
import random
from tempfile import TemporaryDirectory

import numpy as np

from .align import MAX_SKEW_US, PORTRAIT_TRANSFORM, StitchGeometry
from .motion import (
    MOTION_CHANNELS, MOTION_DELTA_LIMIT, MOTION_WINDOW_FRAMES, TEACHER_CHANNEL_COUNT, append_motion_channels,
)
from .preprocess import (
    STITCH_TOP_SENSOR, DepthConfig, add_stitch_arguments, dual_tensor, nearest_background,
    session_backgrounds, stitched_tensor,
)
from .relative_depth import (
    BACKGROUND_FILE, DEPTH_MODES, FAR_WALL_MM, GLOBAL_BACKGROUND, MAX_REL_MM, MIN_REL_MM, RELATIVE_WINDOW_FRAMES,
    RelativeDepthConfig, background_references, capture_date, relative_tensor, save_background_references,
)
from .stitched_input import STITCHED_CHANNELS, STITCHED_MASK, StitchedInput
from .validate_sessions import RAW_SESSIONS, SessionInfo, load_session, scan_sessions

DEFAULT_OUTPUT = RAW_SESSIONS.parents[1] / "generated" / "vl53l9_windows"
EXCLUDED_CLASSES = frozenset({"overlap_check"})
BACKGROUND_CLASS = "idle_background"


@dataclass(frozen=True)
class WindowSource:
    info: SessionInfo
    paired_frames: int


def split_sessions(sources, val_fraction, seed):
    """Split whole sessions per class, keeping singleton classes in training."""
    by_class = defaultdict(list)
    for source in sources:
        by_class[source.info.exercise].append(source)

    rng = random.Random(seed)
    splits = {"train": [], "val": []}
    for name in sorted(by_class):
        group = sorted(by_class[name], key=lambda item: item.info.path)
        rng.shuffle(group)
        val_count = (min(len(group) - 1, max(1, round(len(group) * val_fraction)))
                     if val_fraction > 0 and len(group) > 1 else 0)
        splits["val"].extend(group[:val_count])
        splits["train"].extend(group[val_count:])
    for group in splits.values():
        group.sort(key=lambda item: item.info.path)
    return splits


def split_persons(sources, val_persons, seed, *, include_background=True):
    """Hold out named people while keeping empty-room takes on both sides."""
    val_people = set(val_persons)
    unknown = val_people - {source.info.person for source in sources}
    if unknown:
        raise ValueError(f"--val-persons has no eligible takes for: {', '.join(sorted(unknown))}")

    splits = {"train": [], "val": []}
    backgrounds = {"train": [], "val": []}
    for source in sources:
        split = "val" if source.info.person in val_people else "train"
        groups = backgrounds if source.info.exercise == BACKGROUND_CLASS else splits
        groups[split].append(source)

    train_people = {source.info.person for source in splits["train"]}
    held_out_people = {source.info.person for source in splits["val"]}
    overlap = train_people & held_out_people
    if overlap:
        raise ValueError(f"non-background people appear in train and val: {', '.join(sorted(overlap))}")

    if include_background:
        if len(backgrounds["train"]) + len(backgrounds["val"]) < 2:
            raise ValueError(f"person split requires at least two eligible {BACKGROUND_CLASS} takes")
        for split, other in (("train", "val"), ("val", "train")):
            if not backgrounds[split]:
                pool = backgrounds[other]
                pool.sort(key=lambda source: source.info.path)
                backgrounds[split].append(pool.pop(random.Random(seed).randrange(len(pool))))

    active_classes = {source.info.exercise for source in sources}
    missing = []
    for split, group in splits.items():
        group.extend(backgrounds[split])
        group.sort(key=lambda source: source.info.path)
        missing_classes = active_classes - {source.info.exercise for source in group}
        if missing_classes:
            missing.append(f"{split}: {', '.join(sorted(missing_classes))}")
    if missing:
        raise ValueError("person split is missing active classes in " + "; ".join(missing))
    return splits


def _write_windows(path, tensor, starts, window_frames, normalize=None, *, motion_channels=False):
    path.parent.mkdir(parents=True, exist_ok=True)
    frame_shape = tensor.shape[1:] if normalize is None else (4, *tensor.shape[2:])
    if motion_channels:
        frame_shape = (TEACHER_CHANNEL_COUNT, *frame_shape[1:])
    windows = np.lib.format.open_memmap(
        path, mode="w+", dtype=np.float32, shape=(len(starts), window_frames, *frame_shape),
    )
    for index, start in enumerate(starts):
        window = tensor[start:start + window_frames]
        if normalize is not None:
            window = normalize(window)
        windows[index] = append_motion_channels(window) if motion_channels else window
    windows.flush()
    del windows


def build_dataset(raw_root, output, *, window_frames=None, stride_frames=6, val_fraction=.2, seed=42,
                  config=DepthConfig(), use_background=False, representation="dual",
                  overlap_rows_px=None, sensor_b_dx_px=None, stitch_blend_mode=None,
                  split_mode="session", val_persons=(), depth_mode="absolute", relative_config=RelativeDepthConfig(),
                  exclude_classes=(), motion_channels=False):
    """Write one memory-mappable window tensor per session and a provenance manifest."""
    if depth_mode not in DEPTH_MODES:
        raise ValueError("depth_mode must be absolute or relative")
    use_relative = depth_mode == "relative"
    if window_frames is None:
        window_frames = MOTION_WINDOW_FRAMES if motion_channels or representation == STITCHED_MASK else (RELATIVE_WINDOW_FRAMES if use_relative else 24)
    if motion_channels and (window_frames != MOTION_WINDOW_FRAMES or representation != "dual" or not config.include_masks):
        raise ValueError("--motion-channels requires 32-frame dual windows with both masks")
    if use_relative and (window_frames != RELATIVE_WINDOW_FRAMES or representation != "dual"
                     or not config.include_masks or config.invalid_fill != 0 or use_background):
        raise ValueError("relative depth requires 32-frame dual windows with masks, zero invalid fill "
                         "and --subtract-background disabled")
    if split_mode not in ("session", "person"):
        raise ValueError("split_mode must be session or person")
    val_persons = list(dict.fromkeys(val_persons))
    if split_mode == "person" and not val_persons:
        raise ValueError("--split-mode person requires --val-persons with at least one person ID")
    if split_mode == "session" and val_persons:
        raise ValueError("--val-persons requires --split-mode person")
    if window_frames < 1 or stride_frames < 1 or not 0 <= val_fraction < 1:
        raise ValueError("windows and stride must be positive and val fraction must be in [0, 1)")
    if representation not in ("dual", "stitched", STITCHED_MASK):
        raise ValueError("representation must be dual, stitched or stitched_mask")
    if representation == STITCHED_MASK and not config.include_masks:
        raise ValueError("stitched_mask requires a validity mask")
    defaults = StitchGeometry().with_overrides(overlap_rows_px, sensor_b_dx_px, stitch_blend_mode)
    raw_root = Path(raw_root).resolve()
    output = Path(output).resolve()
    if output == raw_root or raw_root in output.parents:
        raise ValueError("window output must be outside raw_sessions")
    if output.exists():
        raise ValueError(f"output already exists: {output}")

    excluded_classes = EXCLUDED_CLASSES.union(exclude_classes)
    sources, excluded, calibration_takes = [], [], []
    for path in scan_sessions(raw_root):
        name = path.relative_to(raw_root).as_posix()
        exercise = path.parent.name
        is_excluded = exercise in excluded_classes
        use_for_calibration = use_relative and exercise == BACKGROUND_CLASS
        if is_excluded:
            excluded.append({"session": name, "reason": "excluded class"})
            if not use_for_calibration:
                continue
        try:
            session = load_session(path)
            if session.info.path != path:
                raise ValueError("session path resolves to an alias")
        except ValueError as exc:
            if not is_excluded:
                excluded.append({"session": name, "reason": f"validation failed: {exc}"})
            continue
        if use_for_calibration:
            calibration_takes.append(session)
        if is_excluded:
            continue
        paired = len(session.pairs.a_indices)
        if paired < window_frames:
            excluded.append({"session": name, "reason": f"only {paired} pairs for a {window_frames}-frame window"})
            continue
        sources.append(WindowSource(session.info, paired))
    if not sources:
        raise ValueError("no valid training sessions with enough paired frames")

    if split_mode == "person":
        splits = split_persons(sources, val_persons, seed, include_background=BACKGROUND_CLASS not in excluded_classes)
    else:
        splits = split_sessions(sources, val_fraction, seed)
    class_labels = {label: index for index, label in enumerate(sorted({s.info.exercise for s in sources}))}
    normalization = config.as_manifest()
    reference_maps = None
    if use_relative:
        reference_maps = background_references(calibration_takes)
        calibration_takes.clear()
        normalization.update(min_mm=MIN_REL_MM, max_mm=MAX_REL_MM)
    if representation == "stitched":
        normalization["channels"] = ["stitched_depth_norm"]
    manifest = {
        "raw_root": str(raw_root), "representation": representation,
        "window_frames": window_frames, "stride_frames": stride_frames,
        "split_mode": split_mode, "val_persons": val_persons,
        "depth_mode": depth_mode,
        "validation_fraction": val_fraction, "seed": seed,
        "normalization": normalization,
        "background_subtraction": {"enabled": use_background, "scope": "same split, person and source"},
        "alignment": {"portrait_transform": PORTRAIT_TRANSFORM, "max_pair_skew_us": MAX_SKEW_US,
                      **asdict(defaults),
                      "stitch_top_sensor": STITCH_TOP_SENSOR},
        "class_labels": class_labels, "splits": {}, "class_counts": {}, "session_class_counts": {},
        "excluded_classes": sorted(excluded_classes), "excluded": excluded,
    }
    stitched = representation != "dual"
    with_mask = representation == STITCHED_MASK
    if with_mask:
        normalization["channels"] = list(STITCHED_CHANNELS)
        manifest["window_shape"] = list(StitchedInput(window_frames, defaults).shape[1:])
    if motion_channels:
        manifest["motion_channels"] = True
        normalization["channels"].extend(MOTION_CHANNELS)
        normalization["motion_delta_range"] = [-MOTION_DELTA_LIMIT, MOTION_DELTA_LIMIT]
    build_tensor = dual_tensor if representation == "dual" else stitched_tensor
    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=output.parent, prefix=".vl53-windows-") as tmp:
        staged = Path(tmp) / "dataset"
        staged.mkdir()
        if use_relative:
            manifest["relative_depth"] = {
                **asdict(relative_config), "fallback_ref_mm": FAR_WALL_MM, "background_file": BACKGROUND_FILE,
                "background_sha256": save_background_references(staged, reference_maps),
            }
        for split, group in splits.items():
            records, window_counts, session_counts = [], Counter(), Counter()
            backgrounds = [source.info for source in group if source.info.exercise == BACKGROUND_CLASS]
            for source in group:
                session = load_session(source.info.path)
                paired = len(session.pairs.a_indices)
                if paired != source.paired_frames:
                    raise ValueError(f"raw session changed during the build: {source.info.path}")
                start_indices = list(range(0, paired - window_frames + 1, stride_frames))
                relative = source.info.path.relative_to(raw_root)
                reference = nearest_background(source.info, backgrounds) if use_background else None
                refs = session_backgrounds(reference.path) if reference else (None, None)
                geometry = defaults if with_mask else session.info.geometry.with_overrides(
                    overlap_rows_px, sensor_b_dx_px, stitch_blend_mode,
                )
                normalize = None
                if reference_maps is not None:
                    day = capture_date(relative.name)
                    background = reference_maps.get(day, reference_maps[GLOBAL_BACKGROUND])
                    tensor = np.stack(session.aligned_depth(), axis=1)
                    normalize = partial(relative_tensor, background=background, config=relative_config)
                else:
                    stitch_options = {"geometry": geometry, "with_mask": with_mask} if stitched else {}
                    tensor = build_tensor(*session.aligned_depth(), config, refs, **stitch_options)
                # Append the suffix so dots in a session ID cannot collide.
                file = Path(split) / relative.parent / f"{relative.name}.npy"
                _write_windows(staged / file, tensor, start_indices, window_frames, normalize,
                               motion_channels=motion_channels)
                label = source.info.exercise
                records.append({
                    "session": relative.as_posix(), "class": label, "label": class_labels[label],
                    "paired_frames": paired, "window_starts": start_indices, "windows": len(start_indices),
                    "file": file.as_posix(),
                    "background_session": reference.path.relative_to(raw_root).as_posix() if reference else None,
                })
                if stitched:
                    records[-1]["geometry"] = asdict(geometry)
                window_counts[label] += len(start_indices)
                session_counts[label] += 1
            manifest["splits"][split] = records
            manifest["class_counts"][split] = dict(window_counts)
            manifest["session_class_counts"][split] = dict(session_counts)
        (staged / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
        staged.rename(output)
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--raw-root", type=Path, default=RAW_SESSIONS)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    parser.add_argument("--window-frames", type=int, help="Defaults to 24, or 32 for relative depth, motion channels or stitched masks.")
    parser.add_argument("--motion-channels", action="store_true", help="Append two teacher-only depth motion channels.")
    parser.add_argument("--depth-mode", choices=DEPTH_MODES, default="absolute")
    parser.add_argument("--delta-mm", type=float, default=150.0, help="Foreground depth difference in relative mode.")
    parser.add_argument("--min-fg-fraction", type=float, default=.03, help="Minimum foreground fraction in relative mode.")
    parser.add_argument("--stride-frames", type=int, default=6)
    parser.add_argument("--split-mode", choices=("session", "person"), default="session")
    parser.add_argument("--val-persons", nargs="+", default=(), metavar="PERSON",
                        help="Person IDs to hold out in person split mode.")
    parser.add_argument("--exclude-classes", nargs="+", default=[], metavar="CLASS",
                        help="Exclude these exercise classes before splitting and generating windows.")
    parser.add_argument("--val-fraction", type=float, default=.2, help="Validation fraction for session split mode.")
    parser.add_argument("--seed", type=int, default=42)
    parser.add_argument("--representation", choices=("dual", "stitched", STITCHED_MASK), default="dual")
    parser.add_argument("--depth-only", action="store_true")
    parser.add_argument("--invalid-fill", type=int, choices=(0, 1), default=0)
    parser.add_argument("--subtract-background", action="store_true")
    parser.add_argument("--background-threshold-mm", type=float, default=75)
    add_stitch_arguments(parser)
    args = parser.parse_args()
    try:
        config = DepthConfig(invalid_fill=args.invalid_fill, include_masks=not args.depth_only,
                             background_threshold_mm=args.background_threshold_mm)
        manifest = build_dataset(args.raw_root, args.output, window_frames=args.window_frames,
                                 stride_frames=args.stride_frames, val_fraction=args.val_fraction,
                                 seed=args.seed, config=config, use_background=args.subtract_background,
                                 representation=args.representation, overlap_rows_px=args.overlap_rows_px,
                                 sensor_b_dx_px=args.sensor_b_dx_px, stitch_blend_mode=args.blend_mode,
                                 split_mode=args.split_mode, val_persons=args.val_persons, depth_mode=args.depth_mode,
                                 relative_config=RelativeDepthConfig(args.delta_mm, args.min_fg_fraction),
                                 exclude_classes=args.exclude_classes, motion_channels=args.motion_channels)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")
    for split, group in manifest["splits"].items():
        print(f"{split}: {len(group)} sessions, {sum(item['windows'] for item in group)} windows")
    print(f"Excluded sessions: {len(manifest['excluded'])}")
    print(args.output.resolve() / "manifest.json")


if __name__ == "__main__":
    main()
