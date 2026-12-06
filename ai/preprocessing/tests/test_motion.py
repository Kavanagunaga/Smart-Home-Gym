from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

from preprocessing.build_windows import build_dataset
from preprocessing.motion import MOTION_CHANNELS, append_motion_channels
from preprocessing.realtime import RealtimeWindowBuffer
from test_preprocessing import make_session


class MotionChannelsTests(unittest.TestCase):
    def test_signed_clipped_deltas_and_invalid_pairs(self):
        window = np.zeros((32, 4, 54, 42), dtype=np.float32)
        window[:, 1::2] = 1
        window[:, 0::2] = .5
        window[1, 0, 0, :3] = (.625, .875, .75)
        window[1, 2, 0, :3] = (.375, .125, .75)
        window[0, 1, 0, 2] = 0
        window[1, 3, 0, 2] = 0

        privileged = append_motion_channels(window)
        self.assertEqual(privileged.shape, (32, 6, 54, 42))
        self.assertEqual(privileged.dtype, np.float32)
        np.testing.assert_array_equal(privileged[:, :4], window)
        np.testing.assert_array_equal(privileged[0, 4:], 0)
        np.testing.assert_array_equal(privileged[1, 4, 0, :4], [.75, 1., 0., .5])
        np.testing.assert_array_equal(privileged[1, 5, 0, :4], [.25, 0., 0., .5])
        self.assertEqual(privileged[2, 5, 0, 2], 0)
        self.assertEqual(privileged[3, 5, 0, 2], .5)

    def test_builder_resets_motion_at_each_window_and_live_uses_four_channels(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp) / "raw"
            make_session(root, "person_1", "squat", "take", "2026-12-02T10:00:00+05:30", count=40)
            out = Path(tmp) / "windows"
            manifest = build_dataset(root, out, motion_channels=True, stride_frames=8)
            self.assertEqual(manifest["normalization"]["channels"][-2:], list(MOTION_CHANNELS))
            record, = manifest["splits"]["train"]
            windows = np.load(out / record["file"])
            self.assertEqual(windows.shape, (2, 32, 6, 54, 42))
            np.testing.assert_array_equal(windows[:, 0, 4:], 0)
            np.testing.assert_array_equal(windows[:, 1:, 4:], .5)
            self.assertEqual(RealtimeWindowBuffer.from_manifest(out / "manifest.json").input_shape, (1, 32, 4, 54, 42))
