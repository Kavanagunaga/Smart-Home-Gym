from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

from preprocessing.build_windows import build_dataset
from preprocessing.realtime import RealtimeWindowBuffer
from preprocessing.relative_depth import RelativeDepthConfig, relative_tensor
from test_preprocessing import make_session


class RelativeTensorTests(unittest.TestCase):
    def test_below_threshold_idle_uses_far_wall_and_preserves_raw_mask(self):
        depth = np.full((32, 2, 54, 42), 2600, dtype=np.uint16)
        background = depth[0].astype(np.float32)
        depth[:, 0, 0, 0] = 2300  # One foreground pixel per pair is below 3%.
        depth[:, 1, 0, 0] = 12000
        tensor = relative_tensor(depth, (background, background > 0), RelativeDepthConfig())
        self.assertEqual(tensor.shape, (32, 4, 54, 42))
        self.assertEqual(tensor.dtype, np.float32)
        np.testing.assert_array_equal(tensor[:, 0, 0, 0], .75)
        np.testing.assert_array_equal(tensor[:, 2, 0, 1], .5)
        np.testing.assert_array_equal(tensor[:, 1, 0, 0], 1.)
        np.testing.assert_array_equal(tensor[:, 2:, 0, 0], 0.)

    def test_invalid_background_and_strict_delta_select_one_shared_mean(self):
        depth = np.zeros((32, 2, 54, 42), dtype=np.uint16)
        background = np.full((2, 54, 42), 3000, dtype=np.float32)
        background[0, 0, 0] = 0
        depth[:, 0, 0, :2] = (1700, 3200)
        depth[:, 1, 0, :2] = (2100, 2850)  # 2850 is exactly delta=150 below the background.
        tensor = relative_tensor(depth, (background, background > 0), RelativeDepthConfig())
        np.testing.assert_allclose(tensor[:, 0, 0, 0], 2 / 3)
        np.testing.assert_allclose(tensor[:, 2, 0, 0], 1 / 3)
        np.testing.assert_array_equal(tensor[:, 2, 0, 1], 0.)
        np.testing.assert_array_equal(tensor[:, 3, 0, 1], 1.)


class RelativeDatasetTests(unittest.TestCase):
    def make_take(self, person, exercise, date, a, b, *, invalid_background=False):
        a, b = np.asarray(a, dtype=np.uint16), np.asarray(b, dtype=np.uint16)
        take = make_session(self.raw, person, exercise, f"{date}_000000_{person}_{exercise}",
                            "2026-12-02T10:00:00+05:30", count=len(a))
        file = take / "frames.npz"
        with np.load(file, allow_pickle=False) as archive:
            content = dict(archive)
        for sensor, frames in (("sensor_a", a), ("sensor_b", b)):
            content[sensor + "_depth"] = np.broadcast_to(frames[:, None, None], (len(a), 42, 54)).copy()
        if invalid_background:
            content["sensor_a_depth"][:, 0, 0] = 12000
        np.savez(file, **content)
        return take

    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.raw = self.root / "raw"
        self.output = self.root / "out"

    def test_date_and_global_calibration_and_overlapping_realtime_windows(self):
        # Include short, QA-valid calibration takes even though they cannot yield training windows.
        self.make_take("cal_1", "idle_background", "20261130", [3001], [3101], invalid_background=True)
        self.make_take("cal_2", "idle_background", "20261130", [3002], [3102], invalid_background=True)
        self.make_take("cal_3", "idle_background", "20261201", [5000] * 32, [5400] * 32)
        a = np.arange(40) * 20 + 3500
        by_date = {
            day: self.make_take("person_1", "squat", day, a, a + 100)
            for day in ("20261130", "20261202")
        }
        manifest = build_dataset(self.raw, self.output, depth_mode="relative", stride_frames=8)
        self.assertEqual(manifest["window_frames"], 32)
        self.assertEqual(manifest["depth_mode"], "relative")
        ref = self.output / manifest["relative_depth"]["background_file"]
        with np.load(ref, allow_pickle=False) as archive:
            dates = archive["dates"].tolist()
            self.assertEqual(dates, ["global", "20261130", "20261201"])
            self.assertEqual(archive["depth_mm"].shape, (3, 2, 54, 42))
            np.testing.assert_array_equal(archive["depth_mm"][1, :, 0, 0], [3001.5, 3101.5])
            np.testing.assert_array_equal(archive["depth_mm"][0, :, 0, 0], [5000, 5400])
            self.assertFalse(archive["valid_mask"][1, 0, 0, -1])
            self.assertEqual(archive["depth_mm"][1, 0, 0, -1], 0)
            self.assertTrue(archive["valid_mask"][0, 0, 0, -1])

        records = {record["session"]: record for group in manifest["splits"].values() for record in group}
        for day, take in by_date.items():
            with self.subTest(date=day):
                record = records[take.relative_to(self.raw).as_posix()]
                expected = np.load(self.output / record["file"])
                buffer = RealtimeWindowBuffer.from_manifest(self.output / "manifest.json", capture_date=day)
                self.assertEqual(buffer.input_shape, (1, 32, 4, 54, 42))
                actual = []
                with np.load(take / "frames.npz") as archive:
                    for i in range(len(a)):
                        for sensor in ("sensor_b", "sensor_a"):
                            actual.extend(buffer.push_frame(sensor, archive[sensor + "_depth"][i],
                                                           archive[sensor + "_ts_us"][i]))
                actual.extend(buffer.flush())
                np.testing.assert_array_equal(np.concatenate(actual), expected)
                self.assertEqual(expected.shape, (2, 32, 4, 54, 42))
                if day == "20261130":
                    np.testing.assert_array_equal(expected[:, :, 0::2], 0.)
                else:
                    # At overlapping pair index 8, each window has its own mean reference.
                    self.assertAlmostEqual(float(expected[0, 8, 0, 0, 0]), 0.5 + 200 / 1200, places=6)
                    self.assertAlmostEqual(float(expected[1, 0, 0, 0, 0]), 0.5 + 360 / 1200, places=6)

        ref.write_bytes(ref.read_bytes() + b"modified")
        with self.assertRaisesRegex(ValueError, "background reference.*checksum"):
            RealtimeWindowBuffer.from_manifest(self.output / "manifest.json", capture_date="20261130")

    def test_excluded_idle_class_can_still_supply_calibration(self):
        self.make_take("person_1", "idle_background", "20261202", [2600] * 32, [2600] * 32)
        self.make_take("person_1", "squat", "20261202", [1800] * 32, [1900] * 32)
        manifest = build_dataset(self.raw, self.output, depth_mode="relative",
                                 exclude_classes=("idle_background",))
        self.assertEqual(manifest["class_labels"], {"squat": 0})
        self.assertTrue((self.output / manifest["relative_depth"]["background_file"]).is_file())
        self.assertEqual([item["class"] for item in manifest["splits"]["train"]], ["squat"])

    def test_relative_requires_a_calibration_take(self):
        self.make_take("person_1", "squat", "20261202", [1800] * 32, [1900] * 32)
        with self.assertRaisesRegex(ValueError, "idle_background"):
            build_dataset(self.raw, self.output, depth_mode="relative")
        self.assertFalse(self.output.exists())
