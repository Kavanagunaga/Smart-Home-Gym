"""Read preprocessing manifests and augment synchronized dual-sensor windows."""

from bisect import bisect_right
from dataclasses import asdict, dataclass
import hashlib
import itertools
import json
from pathlib import Path, PurePosixPath

import numpy as np
import torch
from torch.utils.data import Dataset

from preprocessing.motion import (
    DEPTH_CHANNELS, MOTION_CHANNELS, MOTION_WINDOW_FRAMES, TEACHER_CHANNEL_COUNT, append_motion_channels,
    append_stitched_motion,
)
from preprocessing.relative_depth import DEPTH_MODES, load_relative_depth
from preprocessing.stitched_input import STITCHED_CHANNELS, STITCHED_MASK, StitchedInput

from .model import HEIGHT, WIDTH, ModelConfig

AI_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_MANIFEST = AI_ROOT / "generated/vl53l9_windows/manifest.json"
DEFAULT_REPORT_DIR = AI_ROOT / "reports/training"
CHANNELS = DEPTH_CHANNELS
OVERLAP_ROWS = 21
SENSOR_B_DX = 3
SEAM_CENTER_ROWS = (HEIGHT - OVERLAP_ROWS + OVERLAP_ROWS // 2, OVERLAP_ROWS // 2)


@dataclass(frozen=True)
class SpatialTransform:
    scale: float
    dy: int
    dx: int
    flipped: bool

    @property
    def sensor_b_dx(self):
        return -SENSOR_B_DX if self.flipped else SENSOR_B_DX

    def horizontal_sources(self, width):
        """Map the translated columns back through the shared calibrated X coordinate."""
        shift = self.sensor_b_dx
        origins = torch.tensor([max(0, -shift), max(0, shift)])[:, None]
        x = torch.arange(width) - self.dx
        cx = (width - 1 + abs(shift)) / 2
        world_x = x + origins
        source = ((world_x - cx) / self.scale + cx).round().long() - origins
        # Clip both native views to the narrower support at each horizontal edge.
        supported = (x >= 0) & (x < width) & ((source >= 0) & (source < width)).all(dim=0)
        return source.clamp(0, width - 1), supported


@dataclass(frozen=True)
class DepthAugment:
    depth_span_mm: float
    invalid_fill: float
    flip_p: float = 0.5
    jitter_mm: float = 20
    max_shift_px: int = 2
    max_temporal_shift: int = 2
    frame_dropout: float = 0.04
    depth_offset_mm: float = 100.0
    scale_jitter: float = 0.0
    pixel_dropout: float = 0.0
    region_dropout_prob: float = 0.0

    def __post_init__(self):
        if not np.isfinite(self.depth_offset_mm) or self.depth_offset_mm < 0:
            raise ValueError("--depth-offset-mm must be finite and nonnegative")
        if self.max_shift_px < 0:
            raise ValueError("--spatial-shift-px must be nonnegative")
        if not 0 <= self.scale_jitter < 1:
            raise ValueError("--scale-jitter must be in [0, 1)")
        if not 0 <= self.pixel_dropout <= 1 or not 0 <= self.region_dropout_prob <= 1:
            raise ValueError("pixel and region dropout probabilities must be in [0, 1]")

    def _apply_spatial(self, window, spatial):
        """Sample depth and masks together about the calibrated waist point."""
        _, channels, height, width = window.shape
        if channels == 2:
            rows = torch.arange(height) - spatial.dy
            cols = torch.arange(width) - spatial.dx
            cy, cx = (height - 1) / 2, (width - 1) / 2
            source_y = ((rows - cy) / spatial.scale + cy).round().long()
            source_x = ((cols - cx) / spatial.scale + cx).round().long()
            valid_y = (rows >= 0) & (rows < height) & (source_y >= 0) & (source_y < height)
            valid_x = (cols >= 0) & (cols < width) & (source_x >= 0) & (source_x < width)
            self._resample(window, source_y, source_x, ~(valid_y[:, None] & valid_x))
            return
        columns, valid_x = spatial.horizontal_sources(width)
        rows = torch.arange(height) - spatial.dy
        for sensor, cy in enumerate(SEAM_CENTER_ROWS):
            # Round relative to the anchor so half-pixel ties agree across sensors.
            source_y = ((rows - cy) / spatial.scale).round().long() + cy
            valid_y = (rows >= 0) & (rows < height) & (source_y >= 0) & (source_y < height)
            outside = ~(valid_y[:, None] & valid_x)
            view = window[:, 2 * sensor:2 * sensor + 2]
            self._resample(view, source_y, columns[sensor], outside)

    def _resample(self, view, rows, cols, outside):
        height, width = view.shape[-2:]
        sampled = view.index_select(-2, rows.clamp(0, height - 1)).index_select(-1, cols.clamp(0, width - 1))
        sampled[:, 0].masked_fill_(outside, self.invalid_fill)
        sampled[:, 1].masked_fill_(outside, 0)
        view.copy_(sampled)

    def _drop_region(self, window, generator):
        frames, _, height, width = window.shape
        side = int(torch.randint(2, 4, (), generator=generator))
        span = int(torch.randint(2, min(6, frames) + 1, (), generator=generator))
        start = int(torch.randint(frames - span + 1, (), generator=generator))
        sensor = 2 * int(torch.randint(window.shape[1] // 2, (), generator=generator))
        y = int(torch.randint(height - side + 1, (), generator=generator))
        x = int(torch.randint(width - side + 1, (), generator=generator))
        region = window[start:start + span, sensor:sensor + 2, y:y + side, x:x + side]
        region[:, 0].fill_(self.invalid_fill)
        region[:, 1].zero_()

    def __call__(self, window, generator=None):
        return self.apply(window, generator)[0]

    def apply(self, window, generator=None):
        """Augment the window and return the sampled spatial transform for diagnostics."""
        frames, _, height, width = window.shape
        flip = torch.rand((), generator=generator).item() < self.flip_p
        if flip:
            window = window.flip(-1)

        shift = self.max_temporal_shift
        frame_shift = int(torch.randint(-shift, shift + 1, (), generator=generator))
        time = torch.arange(frames)
        dropped = torch.rand(frames, generator=generator) < self.frame_dropout
        dropped[0] = False
        # Dropped synchronized pairs hold the last available pair.
        held = torch.where(dropped, 0, time).cummax(0).values
        window = window[(held - frame_shift).clamp(0, frames - 1)]

        shift = self.max_shift_px
        dy, dx = (int(n) for n in torch.randint(-shift, shift + 1, (2,), generator=generator))
        scale = 1.0
        if self.scale_jitter:
            scale += (torch.rand((), generator=generator).item() * 2 - 1) * self.scale_jitter
        spatial = SpatialTransform(scale, dy, dx, flip)
        if scale != 1:
            self._apply_spatial(window, spatial)
        elif dx or dy:
            shifted = torch.empty_like(window)
            shifted[:, 0::2] = self.invalid_fill
            shifted[:, 1::2] = 0
            if abs(dy) < height and abs(dx) < width:
                shifted[:, :, max(dy, 0):height + min(dy, 0), max(dx, 0):width + min(dx, 0)] = (
                    window[:, :, max(-dy, 0):height - max(dy, 0), max(-dx, 0):width - max(dx, 0)]
                )
            window = shifted

        if self.jitter_mm or self.depth_offset_mm:
            depths = window[:, 0::2]
            valid = window[:, 1::2] == 1
            perturbed = depths
            if self.depth_offset_mm:
                offset_mm = (torch.rand((), generator=generator) * 2 - 1) * self.depth_offset_mm
                perturbed = perturbed + offset_mm / self.depth_span_mm
            if self.jitter_mm:
                noise = (torch.rand(depths.shape, generator=generator) * 2 - 1) * (self.jitter_mm / self.depth_span_mm)
                perturbed = perturbed + noise
            depths.copy_(torch.where(valid, perturbed.clamp(0, 1), depths))

        if self.pixel_dropout:
            masks = window[:, 1::2]
            pixels = torch.rand(masks.shape[1:], generator=generator) < self.pixel_dropout
            dropped = (masks == 1) & pixels
            window[:, 0::2].masked_fill_(dropped, self.invalid_fill)
            masks.masked_fill_(dropped, 0)
        if (self.region_dropout_prob and frames >= 2
                and torch.rand((), generator=generator).item() < self.region_dropout_prob):
            self._drop_region(window, generator)
        return window, spatial


@dataclass(frozen=True)
class WindowFile:
    session: str
    path: Path
    label: int
    windows: int

    @property
    def person(self):
        return self.session.split("/", 1)[0]


@dataclass(frozen=True)
class WindowManifest:
    path: Path
    sha256: str
    classes: tuple[str, ...]
    frames: int
    depth_span_mm: float
    invalid_fill: float
    splits: dict[str, tuple[WindowFile, ...]]
    depth_mode: str = "absolute"
    relative_depth: dict | None = None
    stride_frames: int = 1
    stitched_input: StitchedInput | None = None

    @property
    def model_config(self):
        return self.config_for_motion()

    def config_for_motion(self, motion_stride=0):
        if self.stitched_input is not None:
            _, frames, channels, height, width = self.stitched_input.with_stride(motion_stride).shape
            return ModelConfig(frames, channels, len(self.classes), height, width)
        if motion_stride:
            raise ValueError("--motion-stride requires a stitched_mask manifest")
        return ModelConfig(self.frames, len(CHANNELS), len(self.classes))

    @property
    def teacher_model_config(self):
        if self.stitched_input is not None or self.frames != MOTION_WINDOW_FRAMES:
            raise ValueError("the six-channel motion teacher requires 32-frame dual windows")
        return ModelConfig(self.frames, TEACHER_CHANNEL_COUNT, len(self.classes))

    @classmethod
    def load(cls, file):
        path = Path(file).resolve()
        payload = path.read_bytes()
        manifest = json.loads(payload)
        frames = manifest["window_frames"]
        stride = manifest.get("stride_frames", 1)
        mapping = manifest["class_labels"]
        representation = manifest["representation"]
        if (representation not in ("dual", STITCHED_MASK) or type(frames) is not int or frames < 1
                or type(stride) is not int or stride < 1
                or not mapping or any(type(i) is not int for i in mapping.values())
                or sorted(mapping.values()) != list(range(len(mapping)))):
            raise ValueError("expected a dual or stitched_mask manifest, positive window and stride, and contiguous class labels")
        classes = tuple(sorted(mapping, key=mapping.__getitem__))
        norm = manifest["normalization"]
        stored_motion = manifest.get("motion_channels", False)
        stitched_input = StitchedInput.from_manifest(manifest) if representation == STITCHED_MASK else None
        stored_channels = STITCHED_CHANNELS if stitched_input is not None else CHANNELS + (MOTION_CHANNELS if stored_motion else ())
        spatial_shape = stitched_input.shape[-2:] if stitched_input is not None else (HEIGHT, WIDTH)
        if (tuple(norm["channels"]) != stored_channels or norm.get("include_masks") is not True
                or (stored_motion and frames != MOTION_WINDOW_FRAMES)):
            raise ValueError("expected A depth, A mask, B depth and B mask, with optional 32-frame motion channels")
        depth_span = float(norm["max_mm"]) - float(norm["min_mm"])
        invalid_fill = float(norm["invalid_fill"])
        if not np.isfinite(depth_span) or depth_span <= 0 or invalid_fill not in (0, 1):
            raise ValueError("invalid depth normalization in manifest")

        depth_mode = manifest.get("depth_mode", "absolute")
        if depth_mode not in DEPTH_MODES:
            raise ValueError("manifest depth_mode must be absolute or relative")
        relative_depth = None
        if depth_mode == "relative":
            config, _ = load_relative_depth(path, manifest)
            relative_depth = {**asdict(config), "background_sha256": manifest["relative_depth"]["background_sha256"]}

        seen_sessions, seen_files, splits = set(), set(), {}
        for split in ("train", "val"):
            entries = []
            for record in manifest["splits"][split]:
                session = PurePosixPath(record["session"])
                if session.is_absolute() or ".." in session.parts or not session.parts:
                    raise ValueError(f"invalid session path: {session}")
                if session in seen_sessions:
                    raise ValueError(f"session repeated in manifest splits: {session}")
                seen_sessions.add(session)
                label = record["label"]
                if type(label) is not int or mapping.get(record["class"]) != label:
                    raise ValueError(f"class/label mismatch for {session}")
                relative = Path(record["file"])
                window_path = (path.parent / relative).resolve()
                if relative.is_absolute() or not window_path.is_relative_to(path.parent) or window_path.suffix != ".npy":
                    raise ValueError(f"window file must be a relative .npy path under the manifest directory: {relative}")
                stat = window_path.stat()
                identity = (stat.st_dev, stat.st_ino)
                if identity in seen_files:
                    raise ValueError(f"window file repeated in manifest splits: {window_path}")
                seen_files.add(identity)
                windows = record["windows"]
                array = np.load(window_path, mmap_mode="r", allow_pickle=False)
                if (type(windows) is not int or windows < 1 or array.dtype != np.float32
                        or array.shape != (windows, frames, len(stored_channels), *spatial_shape)):
                    raise ValueError(f"unexpected window dtype/shape in {window_path}: {array.dtype} {array.shape}")
                entries.append(WindowFile(str(session), window_path, label, windows))
            if not entries:
                raise ValueError(f"manifest {split} split is empty")
            splits[split] = tuple(entries)
        return cls(path, hashlib.sha256(payload).hexdigest(), classes, frames, depth_span, invalid_fill,
                   splits, depth_mode, relative_depth, stride, stitched_input)

    def dataset(self, split, augment=None, *, include_identity=False, motion_channels=False, motion_stride=0):
        if split != "train" and augment is not None:
            raise ValueError("augmentation is only allowed on the training split")
        if motion_channels and self.stitched_input is not None:
            raise ValueError("teacher motion channels require dual windows")
        self.config_for_motion(motion_stride)
        channels = len(STITCHED_CHANNELS) if self.stitched_input is not None else len(CHANNELS)
        return WindowDataset(self.splits[split], len(self.classes), augment, include_identity=include_identity,
                             motion_channels=motion_channels, channels=channels, motion_stride=motion_stride)


class WindowDataset(Dataset):
    def __init__(self, files, classes, augment, *, include_identity=False, motion_channels=False,
                 channels=len(CHANNELS), motion_stride=0):
        self.files = files
        self.augment = augment
        self.motion_channels = motion_channels
        self.channels = channels
        self.motion_stride = motion_stride
        self.subject_ids = None
        if include_identity:
            people = dict.fromkeys(file.person for file in files)
            ids = {person: index for index, person in enumerate(people)}
            self.subject_ids = tuple(ids[file.person] for file in files)
        self.ends = tuple(itertools.accumulate(file.windows for file in files))
        self._arrays = {}
        counts = [0] * classes
        for file in files:
            counts[file.label] += file.windows
        self.class_counts = tuple(counts)

    def __len__(self):
        return self.ends[-1]

    def __getitem__(self, index):
        if index < 0 or index >= len(self):
            raise IndexError(index)
        source = bisect_right(self.ends, index)
        file = self.files[source]
        if source not in self._arrays:
            self._arrays[source] = np.load(file.path, mmap_mode="r", allow_pickle=False)
        local = index - (self.ends[source - 1] if source else 0)
        stored = self._arrays[source][local]
        if self.motion_channels and self.augment is None and stored.shape[1] == TEACHER_CHANNEL_COUNT:
            window = torch.from_numpy(stored.copy())
        else:
            window = torch.from_numpy(stored[:, :self.channels].copy())
            if self.augment is not None:
                window = self.augment(window)
            if self.motion_channels:
                window = torch.from_numpy(append_motion_channels(window.numpy()))
            if self.motion_stride:
                window = torch.from_numpy(append_stitched_motion(window.numpy(), self.motion_stride))
        if self.subject_ids is not None:
            return window, file.label, self.subject_ids[source], source
        return window, file.label


def class_weights(counts):
    """Mean-normalized inverse square-root training window frequencies."""
    counts = torch.as_tensor(counts, dtype=torch.float32)
    if (counts <= 0).any():
        raise ValueError("every manifest class must have training windows")
    weights = counts.rsqrt()
    return weights / weights.mean()
