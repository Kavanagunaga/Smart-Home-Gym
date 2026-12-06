import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import numpy as np
import onnx
import torch

from training.data import DepthAugment, WindowFile, WindowManifest, class_weights
from training.evaluate import classification_metrics, session_metrics
from training.export import export_onnx
from training.model import ModelConfig, SpatialTemporalClassifier, model_cost


def marked_window():
    tensor = torch.empty(5, 4, 54, 42)
    for sensor in (0, 2):
        valid = tensor[:, sensor + 1].zero_()
        valid[:, 6:48, 5:37] = 1
        depth = tensor[:, sensor].fill_(1)
        depth[:, 6:48, 5:37] = (0.2 + 0.2 * (sensor // 2)
                                + torch.arange(len(tensor))[:, None, None] * 0.05)
    return tensor


class ModelTests(unittest.TestCase):
    def test_spatial_encoder_keeps_neighboring_frames_separate(self):
        model = SpatialTemporalClassifier(ModelConfig(frames=5, channels=4, classes=10)).eval()
        window = torch.rand(2, 5, 4, 54, 42)
        with torch.inference_mode():
            tiled = model.frame_features(window)
            separate = torch.cat([model.spatial(window[:, i]) for i in range(5)], dim=2)
        self.assertEqual(tuple(tiled.shape), (2, 64, 5, 1))
        torch.testing.assert_close(tiled, separate, rtol=1e-4, atol=1e-6)

    def test_static_spatiotemporal_forward_shape_and_budget(self):
        model = SpatialTemporalClassifier(ModelConfig(frames=32, channels=4, classes=10))
        model.eval()
        with torch.inference_mode():
            self.assertEqual(tuple(model(torch.rand(2, 32, 4, 54, 42)).shape), (2, 10))
        count, macs = model_cost(model)
        self.assertEqual(count, sum(parameter.numel() for parameter in model.parameters()))
        self.assertLess(count, 150_000)
        self.assertGreater(macs, count)
        self.assertFalse(any(isinstance(module, (torch.nn.Conv3d, torch.nn.LayerNorm)) for module in model.modules()))

    def test_opset_17_static_onnx_parity_for_two_inputs(self):
        torch.manual_seed(4)
        model = SpatialTemporalClassifier(ModelConfig(frames=32, channels=4, classes=10))
        examples = torch.rand(2, 32, 4, 54, 42)
        with TemporaryDirectory() as tmp:
            file = Path(tmp) / "model.onnx"
            verification = export_onnx(model, file, examples)
            graph = onnx.load(file)
            self.assertEqual(verification["input_shape"], [1, 32, 4, 54, 42])
            self.assertEqual(verification["examples"], 2)
            self.assertLess(verification["max_abs_error"], 1e-4)
            self.assertEqual(graph.opset_import[0].version, 17)
            self.assertEqual(len(graph.graph.input), 1)
            operators = {node.op_type for node in graph.graph.node}
            self.assertTrue(operators <= {"AveragePool", "GlobalAveragePool", "MaxPool", "Conv", "Relu",
                                          "BatchNormalization", "Gemm", "Identity", "Constant", "Reshape",
                                          "Flatten", "Transpose", "Unsqueeze"}, operators)

    def test_onnx_reference_executes_when_runtime_is_absent(self):
        model = SpatialTemporalClassifier(ModelConfig(frames=3, channels=4, classes=10))
        with TemporaryDirectory() as tmp, patch.dict(sys.modules, {"onnxruntime": None}):
            verification = export_onnx(model, Path(tmp) / "model.onnx", torch.rand(1, 3, 4, 54, 42))
        self.assertEqual(verification["backend"], "onnx.reference.ReferenceEvaluator")
        self.assertLess(verification["max_abs_error"], 1e-4)


class AugmentationTests(unittest.TestCase):
    def test_flip_and_jitter_share_coordinates_and_leave_invalid_pixels_exact(self):
        original = marked_window()
        original[:, 0, 0, 1] = 0.75  # Check that noise never modifies even a noncanonical masked pixel.
        augment = DepthAugment(depth_span_mm=2700, invalid_fill=1, flip_p=1, max_shift_px=0,
                               max_temporal_shift=0, frame_dropout=0, depth_offset_mm=0)
        after = augment(original, torch.Generator().manual_seed(7))
        flipped = original.flip(-1)
        np.testing.assert_array_equal(after[:, 1::2], flipped[:, 1::2])
        valid = flipped[:, 1::2].bool()
        diffs = (after[:, 0::2] - flipped[:, 0::2]).abs()
        self.assertEqual(float(diffs[~valid].max()), 0)
        self.assertGreater(float(diffs[valid].max()), 0)
        self.assertLessEqual(float(diffs[valid].max()), 20 / 2700 + 1e-6)

    def test_spatial_padding_temporal_shift_and_dropout_keep_masks_aligned(self):
        original = marked_window()
        aug = DepthAugment(depth_span_mm=2700, invalid_fill=1, flip_p=0, jitter_mm=0,
                           max_shift_px=2, max_temporal_shift=2, frame_dropout=.4)
        after = aug(original, torch.Generator().manual_seed(5))
        self.assertEqual(after.shape, original.shape)
        self.assertFalse(torch.equal(after, original))
        self.assertTrue(set(after[:, 1::2].unique().tolist()) <= {0.0, 1.0})
        self.assertTrue(torch.equal(after[:, 1], after[:, 3]))
        self.assertTrue((after[:, 0::2][~after[:, 1::2].bool()] == 1).all())
        self.assertTrue(torch.allclose((after[:, 2] - after[:, 0])[after[:, 1].bool()],
                                       torch.full_like(after[:, 0][after[:, 1].bool()], 0.2)))

    def test_global_offset_is_shared_by_both_sensors_and_all_frames(self):
        original = marked_window()
        original[:, 0, 0, 1] = 0.75
        original[:, 0, 6, 5] = 0
        original[:, 2, 6, 5] = 1
        valid = original[:, 1::2] == 1
        before = original[:, 0::2].clone()
        augment = DepthAugment(depth_span_mm=2700, invalid_fill=1, flip_p=0, jitter_mm=0,
                               max_shift_px=0, max_temporal_shift=0, frame_dropout=0, depth_offset_mm=100)
        after = augment(original, torch.Generator().manual_seed(7))
        offset = (after[:, 0::2] - before)[0, 0, 7, 6]
        self.assertGreater(abs(float(offset)), 0)
        self.assertLessEqual(abs(float(offset)), 100 / 2700 + 1e-6)
        torch.testing.assert_close(after[:, 0::2], torch.where(valid, (before + offset).clamp(0, 1), before))
        self.assertTrue(torch.equal(after[:, 1::2], original[:, 1::2]))
        self.assertTrue(torch.equal(original[:, 0::2], before))


class ManifestTests(unittest.TestCase):
    def test_real_reader_uses_manifest_splits_and_rejects_session_overlap(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            train, val = "person/curl/take-a", "person/curl/take-b"
            for split in ("train", "val"):
                np.save(root / f"{split}.npy", np.zeros((2, 5, 4, 54, 42), dtype=np.float32))
            manifest = {
                "representation": "dual", "window_frames": 5,
                "normalization": {"min_mm": 300, "max_mm": 3000, "invalid_fill": 0, "include_masks": True,
                                  "channels": ["A_depth_norm", "A_valid_mask", "B_depth_norm", "B_valid_mask"]},
                "class_labels": {"curl": 0},
                "splits": {split: [{"session": session, "class": "curl", "label": 0,
                                   "windows": 2, "file": f"{split}.npy"}]
                           for split, session in (("train", train), ("val", val))},
            }
            file = root / "manifest.json"
            file.write_text(json.dumps(manifest))
            source = WindowManifest.load(file)
            example, target = source.dataset("val")[0]
            self.assertEqual((tuple(example.shape), target), ((5, 4, 54, 42), 0))
            self.assertEqual(source.dataset("train").class_counts, (2,))
            manifest["splits"]["val"][0]["session"] = train
            file.write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "session.*split"):
                WindowManifest.load(file)

    def test_class_weighting_and_macro_f1(self):
        weights = class_weights([4, 16])
        self.assertAlmostEqual(float(weights[0] / weights[1]), 2)
        stats = classification_metrics(np.array([[2, 1], [0, 1]]), ["a", "b"])
        self.assertEqual(stats["accuracy"], .75)
        self.assertAlmostEqual(stats["macro_f1"], (.8 + 2 / 3) / 2)
        self.assertEqual(stats["top_confusions"][0], {"actual": "a", "predicted": "b", "count": 1})


class SessionMetricsTests(unittest.TestCase):
    def test_causal_smoothing_resets_at_take_boundaries(self):
        sessions = [WindowFile("p/a/long", Path("long.npy"), 0, 3),
                    WindowFile("p/b/short", Path("short.npy"), 1, 1)]
        probs = np.array([[.9, .1], [.8, .2], [.4, .6], [.4, .6]])
        result = session_metrics(probs, sessions, ["a", "b"])
        self.assertEqual(result["smoothed_accuracy"], 1)
        self.assertEqual(result["session_accuracy"], 1)
        long, short = result["per_session"]
        self.assertEqual((long["accuracy"], long["smoothed_accuracy"]), (2 / 3, 1))
        self.assertEqual((short["session"], short["majority_prediction"]), ("p/b/short", "b"))

    def test_vote_is_per_take_and_breaks_ties_with_mean_probability(self):
        sessions = [WindowFile("p/a/long", Path("long.npy"), 0, 3),
                    WindowFile("p/a/tied", Path("tied.npy"), 0, 2)]
        probs = np.array([[.9, .1], [.9, .1], [.9, .1], [.55, .45], [.1, .9]])
        result = session_metrics(probs, sessions, ["a", "b"])
        self.assertEqual(result["session_accuracy"], .5)
        self.assertEqual(result["per_session"][1]["majority_prediction"], "b")
        self.assertEqual(result["smoothed_accuracy"], .8)


if __name__ == "__main__":
    unittest.main()
