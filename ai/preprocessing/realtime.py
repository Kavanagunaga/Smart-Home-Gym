"""Build model-ready dual-stream windows from incoming VL53L9CX frames."""

from collections import deque
from datetime import date
import json
from operator import index
from pathlib import Path

import numpy as np

from .align import MAX_SKEW_US, PORTRAIT_SHAPE, PORTRAIT_TRANSFORM, RAW_SHAPE, pair_timestamps, portrait
from .motion import MOTION_CHANNELS, append_stitched_motion
from .preprocess import DepthConfig, dual_tensor, stitched_tensor
from .relative_depth import (
    DEPTH_MODES, GLOBAL_BACKGROUND, RELATIVE_WINDOW_FRAMES, load_relative_depth, relative_tensor,
)
from .stitched_input import STITCHED_MASK, StitchedInput
from .validate_sessions import INVALID_DEPTH_MM


class RealtimeWindowBuffer:
    """Match timestamps with a short lookahead, then emit a window every stride."""

    def __init__(self, window_frames, stride_frames, max_pair_skew_us=MAX_SKEW_US, config=DepthConfig(), *,
                 relative_config=None, background_maps=None, capture_date=None, stitched_input=None):
        self.window_frames = index(window_frames)
        self.stride_frames = index(stride_frames)
        self.max_pair_skew_us = index(max_pair_skew_us)
        if self.window_frames < 1 or self.stride_frames < 1 or self.max_pair_skew_us < 0:
            raise ValueError("window and stride must be positive and maximum pair skew must be nonnegative")
        if not config.include_masks:
            raise ValueError("live inference requires both validity-mask channels")
        if relative_config is not None and (self.window_frames != RELATIVE_WINDOW_FRAMES or not background_maps):
            raise ValueError("relative depth requires 32 frames and calibrated background maps")
        self.config = config
        self.depth_mode = "absolute" if relative_config is None else "relative"
        self._relative_config = relative_config
        self._background_maps = background_maps
        self._capture_date = capture_date
        self.invalid_depth_mm = INVALID_DEPTH_MM
        self.portrait_transform = PORTRAIT_TRANSFORM
        self.input_shape = (1, self.window_frames, len(self.config.channels), *PORTRAIT_SHAPE)
        self._stitched_input = stitched_input
        if stitched_input is not None:
            if stitched_input.frames != self.window_frames:
                raise ValueError("stitched replay window length differs from the manifest")
            self.input_shape = stitched_input.shape
        self._ring = deque(maxlen=self.window_frames)
        self.reset()

    @classmethod
    def from_manifest(cls, manifest_path, window_frames=None, stride_frames=None, *, capture_date=None, motion_stride=0):
        """Use the local capture date on each reset, or an explicit YYYYMMDD for replay."""
        manifest = json.loads(Path(manifest_path).read_text())
        normalization = manifest["normalization"]
        alignment = manifest["alignment"]
        representation = manifest["representation"]
        if representation not in ("dual", STITCHED_MASK) or manifest["background_subtraction"]["enabled"]:
            raise ValueError("live inference requires dual or stitched_mask windows with background subtraction disabled")
        stitched_input = None
        if representation == STITCHED_MASK:
            stitched_input = StitchedInput.from_manifest(manifest).with_stride(motion_stride)
        elif motion_stride:
            raise ValueError("motion stride is only supported for stitched_mask")
        if alignment["portrait_transform"] != PORTRAIT_TRANSFORM:
            raise ValueError("manifest portrait transform differs from the clockwise live transform")
        if normalization["invalid_depth_mm"] != INVALID_DEPTH_MM:
            raise ValueError(f"manifest invalid_depth_mm must be {INVALID_DEPTH_MM}")
        mode = manifest.get("depth_mode", "absolute")
        if mode not in DEPTH_MODES:
            raise ValueError("manifest depth_mode must be absolute or relative")
        relative_config, background_maps = None, None
        if mode == "relative":
            relative_config, background_maps = load_relative_depth(manifest_path, manifest)
            config = DepthConfig()
        else:
            config = DepthConfig(min_mm=normalization["min_mm"], max_mm=normalization["max_mm"],
                                 invalid_fill=normalization["invalid_fill"])
        stored_channels = config.channels + (list(MOTION_CHANNELS) if manifest.get("motion_channels") else [])
        if ((stitched_input is None and normalization["channels"] != stored_channels)
                or normalization["output_dtype"] != "float32"):
            raise ValueError("manifest channel order or dtype differs from the live tensor")
        return cls(manifest["window_frames"] if window_frames is None else window_frames,
                   manifest["stride_frames"] if stride_frames is None else stride_frames,
                   alignment["max_pair_skew_us"], config, relative_config=relative_config,
                   background_maps=background_maps, capture_date=capture_date, stitched_input=stitched_input)

    def reset(self):
        self._pending = ([], [])
        self._latest_ts_us = None
        self._ring.clear()
        self.paired_frames = 0
        if self._background_maps is not None:
            day = self._capture_date if self._capture_date is not None else date.today().strftime("%Y%m%d")
            self._background = self._background_maps.get(day, self._background_maps[GLOBAL_BACKGROUND])

    def push_frame(self, sensor, depth_u16, ts_us):
        """Return a list of newly ready tensors, in chronological order."""
        if sensor not in ("sensor_a", "sensor_b"):
            raise ValueError("sensor must be sensor_a or sensor_b")
        if depth_u16.shape != RAW_SHAPE or depth_u16.dtype != np.uint16:
            raise ValueError(f"expected uint16 sensor depth with shape {RAW_SHAPE}")
        ts_us = index(ts_us)
        if not 0 <= ts_us < 2**64:
            raise ValueError("timestamp must fit uint64")
        if self._latest_ts_us is None:
            self._latest_ts_us = ts_us
        # Allow a later arrival to take the nearer partner. Retain a bounded
        # time horizon so a stalled sensor cannot accumulate a take's worth of frames.
        lookahead_us = 2 * max(1, self.max_pair_skew_us)
        cutoff = self._latest_ts_us - lookahead_us
        if ts_us <= cutoff - self.max_pair_skew_us // 2:
            return []
        self._pending[sensor == "sensor_b"].append((ts_us, depth_u16.copy()))
        self._latest_ts_us = max(self._latest_ts_us, ts_us)
        return self._emit_through(self._latest_ts_us - lookahead_us)

    def flush(self):
        """Finalize pending pairs at EOF during offline replay."""
        if self._latest_ts_us is None:
            return []
        windows = self._emit_through(self._latest_ts_us)
        self._pending = ([], [])
        return windows

    def _emit_through(self, cutoff):
        a, b = self._pending
        pairs = pair_timestamps([ts for ts, _ in a], [ts for ts, _ in b], self.max_pair_skew_us)
        used_a, used_b = set(), set()
        windows = []
        for i, j, midpoint in zip(pairs.a_indices, pairs.b_indices, pairs.timestamps_us):
            if int(midpoint) > cutoff:
                break
            used_a.add(i)
            used_b.add(j)
            depth_a, depth_b = portrait(a[i][1]), portrait(b[j][1])
            if self._stitched_input is not None:
                pair = stitched_tensor(depth_a[None], depth_b[None], self.config,
                                       geometry=self._stitched_input.geometry, with_mask=True)[0]
            elif self._relative_config is not None:
                pair = np.stack((depth_a, depth_b))
            else:
                pair = dual_tensor(depth_a[None], depth_b[None], self.config)[0]
            self._ring.append(pair)
            self.paired_frames += 1
            extra = self.paired_frames - self.window_frames
            if extra >= 0 and extra % self.stride_frames == 0:
                window = np.stack(self._ring)
                if self._stitched_input is not None:
                    window = append_stitched_motion(window, self._stitched_input.motion_stride)
                elif self._relative_config is not None:
                    window = relative_tensor(window, self._background, self._relative_config)
                windows.append(window[None])
        # An older unmatched timestamp can no longer form a pair beyond the cutoff.
        expired = cutoff - self.max_pair_skew_us // 2
        for stream, used in zip(self._pending, (used_a, used_b)):
            stream[:] = [item for i, item in enumerate(stream) if i not in used and item[0] > expired]
        return windows
