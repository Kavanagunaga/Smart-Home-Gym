"""Apply the capture dashboard's portrait orientation and pair original frame indices."""

from dataclasses import dataclass
from heapq import heappop, heappush

import numpy as np

RAW_SHAPE = (42, 54)
PORTRAIT_SHAPE = (54, 42)
PORTRAIT_TRANSFORM = "np.rot90(depth, k=-1, axes=(-2, -1))"
MAX_SKEW_US = 50_000
OVERLAP_ROWS = 28
SENSOR_B_DX = 3
MAX_OVERLAP_ROWS = 40
MAX_SENSOR_B_DX = 10
STITCH_BLEND_MODES = ("seam_cut", "depth_gated_blend")


@dataclass(frozen=True)
class StitchGeometry:
    overlap_rows_px: int = OVERLAP_ROWS
    sensor_b_dx_px: int = SENSOR_B_DX
    stitch_blend_mode: str = "seam_cut"

    def __post_init__(self):
        if type(self.overlap_rows_px) is not int or not 0 <= self.overlap_rows_px <= MAX_OVERLAP_ROWS:
            raise ValueError(f"overlap_rows_px must be an integer from 0 to {MAX_OVERLAP_ROWS}")
        if type(self.sensor_b_dx_px) is not int or abs(self.sensor_b_dx_px) > MAX_SENSOR_B_DX:
            raise ValueError(f"sensor_b_dx_px must be an integer from {-MAX_SENSOR_B_DX} to {MAX_SENSOR_B_DX}")
        if self.stitch_blend_mode not in STITCH_BLEND_MODES:
            raise ValueError("stitch_blend_mode must be seam_cut or depth_gated_blend")

    def with_overrides(self, overlap_rows_px=None, sensor_b_dx_px=None, stitch_blend_mode=None):
        return StitchGeometry(
            self.overlap_rows_px if overlap_rows_px is None else overlap_rows_px,
            self.sensor_b_dx_px if sensor_b_dx_px is None else sensor_b_dx_px,
            self.stitch_blend_mode if stitch_blend_mode is None else stitch_blend_mode,
        )


@dataclass(frozen=True)
class Pairs:
    a_indices: np.ndarray
    b_indices: np.ndarray
    skew_us: np.ndarray
    timestamps_us: np.ndarray


def portrait(depth):
    """Rotate clockwise so out[y, x] = raw[41 - x, y], with no mirroring."""
    if depth.shape[-2:] != RAW_SHAPE:
        raise ValueError(f"expected trailing depth shape {RAW_SHAPE}, got {depth.shape}")
    return np.rot90(depth, k=-1, axes=(-2, -1))


def pair_timestamps(ts_a, ts_b, max_skew_us=MAX_SKEW_US):
    """Match closest available A/B timestamps one-to-one, then order by pair midpoint."""
    if max_skew_us < 0:
        raise ValueError("max_skew_us must be nonnegative")
    # Match the capture app's closest-first selection and tie order. Use Python
    # integers so subtraction and midpoint arithmetic cannot wrap at uint64.
    frames = sorted((int(ts), sensor, index)
                    for sensor, timestamps in enumerate((ts_a, ts_b))
                    for index, ts in enumerate(timestamps))
    count = len(frames)
    previous = list(range(-1, count - 1))
    following = list(range(1, count + 1))
    candidates = []

    def queue_pair(left, right):
        left_ts, left_sensor, _ = frames[left]
        right_ts, right_sensor, _ = frames[right]
        skew = right_ts - left_ts
        if left_sensor != right_sensor and skew <= max_skew_us:
            heappush(candidates, (skew, left, right))

    # The closest two unmatched frames from different sensors are adjacent.
    for left in range(count - 1):
        queue_pair(left, left + 1)

    matches = []
    while candidates:
        skew, left, right = heappop(candidates)
        if following[left] != right:
            continue
        left_ts, left_sensor, left_index = frames[left]
        right_ts, _, right_index = frames[right]
        a, b = (left_index, right_index) if left_sensor == 0 else (right_index, left_index)
        matches.append(((left_ts + right_ts) // 2, a, b, skew))

        before, after = previous[left], following[right]
        following[left] = following[right] = -1
        if before >= 0:
            following[before] = after
        if after < count:
            previous[after] = before
            if before >= 0:
                queue_pair(before, after)

    matches.sort()
    return Pairs(
        np.array([a for _, a, _, _ in matches], dtype=np.intp),
        np.array([b for _, _, b, _ in matches], dtype=np.intp),
        np.array([skew for _, _, _, skew in matches], dtype=np.uint64),
        np.array([ts for ts, _, _, _ in matches], dtype=np.uint64),
    )
