from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

from preprocessing.build_windows import build_dataset
from preprocessing.motion import append_stitched_motion
from preprocessing.realtime import RealtimeWindowBuffer
from test_preprocessing import make_session


class StitchedMaskTests(unittest.TestCase):
    def test_build_and_replay_share_geometry_mask_and_motion(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp) / "raw"
            take = make_session(root, "p", "squat", "take", "2026-12-03T08:00:00+05:30", count=40)
            source = take / "frames.npz"
            with np.load(source) as archive:
                payload = dict(archive)
            a = np.full((40, 54, 42), 900, np.uint16)
            b = np.full_like(a, 1100)
            a[:, 0, 3] = 12000
            a[:, 32, 3] = 12000  # Valid B fills this seam pixel.
            a[:, 33, 4] = b[:, 1, 1] = 12000
            payload["sensor_a_depth"] = np.rot90(a, axes=(-2, -1))
            payload["sensor_b_depth"] = np.rot90(b, axes=(-2, -1))
            np.savez(source, **payload)

            out = Path(tmp) / "windows"
            manifest = build_dataset(root, out, stride_frames=8, representation="stitched_mask",
                                     overlap_rows_px=22, sensor_b_dx_px=3, stitch_blend_mode="depth_gated_blend")
            self.assertEqual(manifest["window_shape"], [32, 2, 86, 39])
            self.assertEqual(manifest["normalization"]["channels"], ["stitched_depth_norm", "stitched_valid_mask"])
            entry, = manifest["splits"]["train"]
            windows = np.load(out / entry["file"])
            self.assertEqual(windows.shape, (2, 32, 2, 86, 39))
            self.assertEqual(windows.dtype, np.float32)
            np.testing.assert_array_equal(windows[:, :, :, 0, 0], 0)
            np.testing.assert_array_equal(windows[:, :, 1, 32, 0], 1)
            np.testing.assert_allclose(windows[:, :, 0, 32, 0], 800 / 2700)
            np.testing.assert_array_equal(windows[:, :, :, 33, 1], 0)
            np.testing.assert_allclose(windows[:, :, 0, 33, 0], (600 + 200/21) / 2700, atol=1e-7)

            buffer = RealtimeWindowBuffer.from_manifest(out / "manifest.json", motion_stride=6)
            self.assertEqual(buffer.input_shape, (1, 32, 3, 86, 39))
            live = []
            for i in range(40):
                for sensor in ("sensor_a", "sensor_b"):
                    live.extend(buffer.push_frame(sensor, payload[sensor + "_depth"][i], payload[sensor + "_ts_us"][i]))
            live.extend(buffer.flush())
            np.testing.assert_array_equal(np.concatenate(live), np.stack([append_stitched_motion(w, 6) for w in windows]))

    def test_stride_six_warmup_stationary_changes_and_invalid_pairs(self):
        window = np.full((32, 2, 2, 4), 1, dtype=np.float32)
        window[:, 0] = .5
        window[6, 0, 0] = (.5, .6, .2, .8)
        window[0, 1, 1, 0] = 0
        window[6, 1, 1, 1] = 0
        motion = append_stitched_motion(window, 6)
        self.assertEqual(motion.shape, (32, 3, 2, 4))
        np.testing.assert_array_equal(motion[:, :2], window)
        np.testing.assert_array_equal(motion[:6, 2], 0)
        np.testing.assert_allclose(motion[6, 2, 0], [.5, .75, 0, 1], atol=1e-7)
        np.testing.assert_array_equal(motion[6, 2, 1], [0, 0, .5, .5])
