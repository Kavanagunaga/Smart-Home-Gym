"""Append normalized frame-to-frame motion for the privileged teacher."""

import numpy as np

DEPTH_CHANNELS = ("A_depth_norm", "A_valid_mask", "B_depth_norm", "B_valid_mask")
MOTION_CHANNELS = ("A_motion_delta", "B_motion_delta")
MOTION_WINDOW_FRAMES = 32
MOTION_DELTA_LIMIT = .25
TEACHER_CHANNEL_COUNT = len(DEPTH_CHANNELS) + len(MOTION_CHANNELS)


def append_motion_channels(window):
    """Append A and B motion to one (T, 4, H, W) float32 depth window."""
    if window.ndim != 4 or window.shape[1] != len(DEPTH_CHANNELS):
        raise ValueError("motion channels require A depth, A mask, B depth and B mask")
    depth = window[:, 0::2]
    valid = window[:, 1::2] == 1
    motion = depth_delta(depth, valid, 1, MOTION_DELTA_LIMIT)
    return np.concatenate((window, motion), axis=1)


def append_stitched_motion(window, stride):
    """Append normalized depth change over K frames to a stitched depth/mask window."""
    if window.ndim != 4 or window.shape[1] != 2 or type(stride) is not int or stride < 0:
        raise ValueError("stitched motion requires (T, 2, H, W) and a nonnegative stride")
    if stride == 0:
        return window
    motion = depth_delta(window[:, :1], window[:, 1:2] == 1, stride, .20)
    return np.concatenate((window, motion), axis=1)


def depth_delta(depth, valid, stride, limit):
    motion = np.zeros_like(depth)
    if stride < len(depth):
        steps = motion[stride:]
        np.subtract(depth[stride:], depth[:-stride], out=steps)
        steps += limit
        steps /= 2 * limit
        np.clip(steps, 0, 1, out=steps)
        steps[~(valid[stride:] & valid[:-stride])] = 0
    return motion
