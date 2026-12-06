"""Calibrate empty-room depth and normalize paired windows against one reference."""

from collections import defaultdict
from dataclasses import dataclass
from datetime import datetime
import hashlib
from io import BytesIO
from pathlib import Path

import numpy as np

from .align import PORTRAIT_SHAPE, portrait
from .preprocess import background_reference
from .validate_sessions import valid_depth

DEPTH_MODES = ("absolute", "relative")
RELATIVE_WINDOW_FRAMES = 32
MIN_REL_MM = -600.0
MAX_REL_MM = 600.0
FAR_WALL_MM = 2600.0
BACKGROUND_FILE = "background_ref.npz"
GLOBAL_BACKGROUND = "global"


@dataclass(frozen=True)
class RelativeDepthConfig:
    delta_mm: float = 150.0
    min_fg_fraction: float = .03

    def __post_init__(self):
        if not np.isfinite(self.delta_mm) or self.delta_mm < 0:
            raise ValueError("--delta-mm must be finite and nonnegative")
        if not 0 <= self.min_fg_fraction <= 1:
            raise ValueError("--min-fg-fraction must be in [0, 1]")


def capture_date(take_name):
    """Read a calendar date from the capture folder prefix."""
    prefix = take_name[:8]
    if len(prefix) == 8 and prefix.isascii() and prefix.isdigit():
        try:
            datetime.strptime(prefix, "%Y%m%d")
        except ValueError:
            return GLOBAL_BACKGROUND
        return prefix
    return GLOBAL_BACKGROUND


def background_references(takes):
    """Pool all valid idle samples per camera, both by date and across dates."""
    if not takes:
        raise ValueError("relative depth requires at least one QA-valid idle_background take")
    by_date = defaultdict(list)
    for take in takes:
        day = capture_date(take.info.path.name)
        if day != GLOBAL_BACKGROUND:
            by_date[day].append(take)

    maps = {}
    for day, group in [(GLOBAL_BACKGROUND, takes), *sorted(by_date.items())]:
        sensor_maps = []
        for sensor in ("a_depth", "b_depth"):
            frames = np.concatenate([getattr(take, sensor) for take in group])
            sensor_maps.append(background_reference(portrait(frames)))
        depth = np.stack(sensor_maps)
        valid = np.isfinite(depth)
        maps[day] = (np.where(valid, depth, np.float32(0)), valid)
    return maps


def save_background_references(directory, maps):
    path = directory / BACKGROUND_FILE
    np.savez_compressed(path, dates=np.array(list(maps)), depth_mm=np.stack([depth for depth, _ in maps.values()]),
                        valid_mask=np.stack([valid for _, valid in maps.values()]))
    return hashlib.sha256(path.read_bytes()).hexdigest()


def load_relative_depth(manifest_path, manifest):
    """Load and verify the exact maps pinned by a relative-depth manifest."""
    settings = manifest.get("relative_depth")
    if not isinstance(settings, dict):
        raise ValueError("relative_depth settings are missing from the manifest")
    normalization = manifest["normalization"]
    if (manifest["window_frames"] != RELATIVE_WINDOW_FRAMES or normalization["min_mm"] != MIN_REL_MM
            or normalization["max_mm"] != MAX_REL_MM or normalization["invalid_fill"] != 0
            or normalization.get("include_masks") is not True or settings.get("fallback_ref_mm") != FAR_WALL_MM):
        raise ValueError("relative depth requires 32 frames with masks, a ±600 mm range, "
                         "zero invalid fill and 2600 mm fallback")
    try:
        config = RelativeDepthConfig(settings["delta_mm"], settings["min_fg_fraction"])
        filename = Path(settings["background_file"])
    except (KeyError, TypeError) as exc:
        raise ValueError("incomplete relative_depth settings in the manifest") from exc
    directory = Path(manifest_path).resolve().parent
    path = (directory / filename).resolve()
    if filename.is_absolute() or not path.is_relative_to(directory):
        raise ValueError("background_file must be relative to the manifest directory")
    payload = path.read_bytes()
    if hashlib.sha256(payload).hexdigest() != settings.get("background_sha256"):
        raise ValueError("background reference does not match the manifest checksum")
    with np.load(BytesIO(payload), allow_pickle=False) as archive:
        dates = archive["dates"].tolist()
        depth, valid = archive["depth_mm"], archive["valid_mask"]
    if (not isinstance(dates, list) or not all(isinstance(day, str) for day in dates)
            or len(dates) != len(set(dates)) or GLOBAL_BACKGROUND not in dates
            or depth.shape != (len(dates), 2, *PORTRAIT_SHAPE) or valid.shape != depth.shape
            or depth.dtype != np.float32 or valid.dtype != np.bool_
            or not np.array_equal(valid_depth(depth), valid) or not np.all(depth[~valid] == 0)):
        raise ValueError("invalid depth maps or masks in the background reference")
    return config, dict(zip(dates, zip(depth, valid)))


def relative_tensor(depth, background, config):
    """Encode a uint16 (T, 2, H, W) portrait window with one shared O(N) reference."""
    background_mm, background_valid = background
    valid = valid_depth(depth)
    foreground = valid & (~background_valid | ((background_mm - depth) > config.delta_mm))
    count = np.count_nonzero(foreground)
    reference = FAR_WALL_MM
    if count and count >= config.min_fg_fraction * np.count_nonzero(valid):
        reference = int(np.sum(depth, where=foreground, dtype=np.uint64)) / count
    values = np.float32(reference) - depth
    np.clip(values, MIN_REL_MM, MAX_REL_MM, out=values)
    values -= MIN_REL_MM
    values /= MAX_REL_MM - MIN_REL_MM
    values[~valid] = 0
    return np.stack((values[:, 0], valid[:, 0], values[:, 1], valid[:, 1]), axis=1)
