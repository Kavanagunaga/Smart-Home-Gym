import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np

from preprocessing.align import PORTRAIT_TRANSFORM
from preprocessing.onnx_classifier import CausalWindowSmoother, OnnxClassifier
from preprocessing.realtime import RealtimeWindowBuffer


ROOT = Path(__file__).resolve().parents[2]
ASSETS = ROOT
MANIFEST = ASSETS / "generated/vl53l9_windows/manifest.json"
MODEL = ASSETS / "reports/training/multiperson_16cls_stable/model.onnx"


def replay(buffer, path):
    with np.load(path, allow_pickle=False) as raw:
        sensors = ("sensor_a", "sensor_b")
        events = sorted((int(rx), sensor, i)
                        for sensor in sensors for i, rx in enumerate(raw[f"{sensor}_rx_ns"]))
        depths = {sensor: raw[f"{sensor}_depth"] for sensor in sensors}
        timestamps = {sensor: raw[f"{sensor}_ts_us"] for sensor in sensors}
        for _, sensor, i in events:
            yield from buffer.push_frame(sensor, depths[sensor][i], timestamps[sensor][i])
        yield from buffer.flush()


class RealtimeTests(unittest.TestCase):
    def make_buffer(self, window=1, stride=1):
        return RealtimeWindowBuffer(window_frames=window, stride_frames=stride)

    def test_exact_match_wins_over_a_lost_frame_at_skew_limit(self):
        buffer = self.make_buffer()
        raw = np.full((42, 54), 300, np.uint16)
        buffer.push_frame("sensor_a", raw, 0)
        expected = np.full((42, 54), 3000, np.uint16)
        expected[41, 0] = 12000
        buffer.push_frame("sensor_b", raw, 50_000)
        buffer.push_frame("sensor_a", expected, 50_000)
        [window] = buffer.flush()
        self.assertEqual(window.shape, (1, 1, 4, 54, 42))
        self.assertEqual(window.dtype, np.float32)
        np.testing.assert_array_equal(window[0, 0, :, 0, 0], [0., 0., 0., 1.])
        np.testing.assert_array_equal(window[0, 0, :, 0, 41], [1., 1., 0., 1.])

    def test_inclusive_pair_skew_and_no_cross_take_pairs(self):
        buffer = self.make_buffer()
        raw = np.full((42, 54), 550, np.uint16)
        buffer.push_frame("sensor_a", raw, 0)
        buffer.push_frame("sensor_b", raw, 50_001)
        self.assertEqual(buffer.flush(), [])
        buffer.reset()
        buffer.push_frame("sensor_a", raw, 900_000)
        buffer.reset()
        buffer.push_frame("sensor_b", raw, 50_000)
        self.assertEqual(buffer.flush(), [])
        buffer.push_frame("sensor_a", raw, 0)
        buffer.push_frame("sensor_b", raw, 50_000)
        self.assertEqual(len(buffer.flush()), 1)

    def test_first_full_window_then_stride_and_reset(self):
        buffer = self.make_buffer(window=4, stride=2)
        raw = np.full((42, 54), 550, np.uint16)
        emitted = []
        for ts in range(0, 1_000_000, 100_000):
            emitted.extend(buffer.push_frame("sensor_a", raw, ts))
            emitted.extend(buffer.push_frame("sensor_b", raw, ts))
            # One-sided advancement can release a pair as well.
        self.assertEqual(len(emitted), 3)
        self.assertEqual(len(buffer.flush()), 1)
        buffer.reset()
        for ts in range(3):
            emitted.extend(buffer.push_frame("sensor_a", raw, ts))
            self.assertEqual(buffer.push_frame("sensor_b", raw, ts), [])
        self.assertEqual(buffer.flush(), [])

    def test_manifest_reads_limits_and_checks_channel_order(self):
        manifest = {
            "representation": "dual",
            "window_frames": 32, "stride_frames": 8,
            "background_subtraction": {"enabled": False},
            "alignment": {"portrait_transform": PORTRAIT_TRANSFORM, "max_pair_skew_us": 40_000},
            "normalization": {
                "min_mm": 400, "max_mm": 2400, "invalid_fill": 1, "invalid_depth_mm": 12000,
                "output_dtype": "float32",
                "channels": ["A_depth_norm", "A_valid_mask", "B_depth_norm", "B_valid_mask"],
            },
        }
        with TemporaryDirectory() as temp:
            path = Path(temp) / "manifest.json"
            path.write_text(json.dumps(manifest))
            buffer = RealtimeWindowBuffer.from_manifest(path, window_frames=1, stride_frames=2)
            self.assertEqual(buffer.input_shape, (1, 1, 4, 54, 42))
            self.assertEqual(buffer.stride_frames, 2)
            self.assertEqual(buffer.max_pair_skew_us, 40_000)
            self.assertEqual(buffer.invalid_depth_mm, 12000)
            self.assertEqual((buffer.config.min_mm, buffer.config.max_mm, buffer.config.invalid_fill), (400, 2400, 1))
            manifest["normalization"]["channels"].reverse()
            path.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "channel"):
                RealtimeWindowBuffer.from_manifest(path)


class SmootherTests(unittest.TestCase):
    def test_averages_probabilities_and_forgets_previous_take(self):
        smoother = CausalWindowSmoother(window_size=3, num_classes=3)
        for logits in ([10, 0, 0], [10, 0, 0]):
            smoother.update(logits)
        result = smoother.update([0, 100, 0], inference_ms=1.25)
        self.assertEqual((result.raw_prediction, result.smoothed_prediction), (1, 0))
        self.assertAlmostEqual(result.confidence, 2 / 3, places=3)
        self.assertEqual([item[0] for item in result.top3], [0, 1, 2])
        self.assertEqual(result.inference_ms, 1.25)
        result = smoother.update([0, 100, 0])
        self.assertEqual(result.smoothed_prediction, 1)
        self.assertAlmostEqual(result.confidence, 2 / 3, places=3)
        smoother.reset()
        result = smoother.update([0, 100, 0])
        self.assertEqual((result.raw_prediction, result.smoothed_prediction), (1, 1))
        self.assertAlmostEqual(result.confidence, 1.)


@unittest.skipUnless(MANIFEST.exists(), "requires the project window manifest and recordings")
class RecordedInferenceTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        manifest = json.loads(MANIFEST.read_text())
        raw_root = Path(manifest["raw_root"])
        for record in manifest["splits"]["val"] + manifest["splits"]["train"]:
            raw = raw_root / record["session"] / "frames.npz"
            expected = MANIFEST.parent / record["file"]
            if raw.is_file() and expected.is_file():
                buffer = RealtimeWindowBuffer.from_manifest(MANIFEST)
                cls.windows = np.concatenate(list(replay(buffer, raw)))
                cls.expected = np.load(expected, mmap_mode="r")
                return
        raise unittest.SkipTest("requires a raw recording and its generated dataset windows")

    def test_replay_matches_build_windows_output(self):
        self.assertEqual(self.windows.shape, self.expected.shape)
        error = float(np.max(np.abs(self.expected - self.windows)))
        print(f"\nRecorded replay {len(self.windows)} windows, max abs diff {error:g}", flush=True)
        self.assertLess(error, 1e-5)

    @unittest.skipUnless(MODEL.exists(), "requires the stable FP32 ONNX model")
    def test_onnx_on_live_replay_windows(self):
        classifier = OnnxClassifier(MODEL, MANIFEST, provider="cpu")
        smoother = CausalWindowSmoother(num_classes=len(classifier.labels))
        self.assertEqual(classifier.input_shape, (1, 32, 4, 54, 42))
        classifier.run(self.windows[:1])  # Warm up the model before timing.
        latency = []
        for window in self.windows[:20]:
            logits, elapsed = classifier.run(window[None])
            self.assertEqual(logits.shape, (1, 16))
            self.assertTrue(np.isfinite(logits).all())
            result = classifier.describe(smoother.update(logits[0], elapsed))
            self.assertIn(result["smoothed_prediction"], classifier.labels)
            self.assertEqual(len(result["top3"]), 3)
            self.assertGreater(elapsed, 0.)
            latency.append(elapsed)
        print(f"\n{classifier.provider} over {len(latency)} windows: "
              f"median {np.median(latency):.2f} ms, p95 {np.percentile(latency, 95):.2f} ms", flush=True)


if __name__ == "__main__":
    unittest.main()
