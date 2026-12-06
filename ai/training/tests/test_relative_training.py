from pathlib import Path
from tempfile import TemporaryDirectory
from types import SimpleNamespace
import unittest

import numpy as np
import onnx
import torch

from preprocessing.relative_depth import RelativeDepthConfig, relative_tensor
from training.export import export_onnx
from training.model import ModelConfig, SpatialTemporalClassifier
from training.train import training_augmentation


class RelativeTrainingTests(unittest.TestCase):
    def test_relative_disables_offset_and_keeps_other_augmentations(self):
        args = SimpleNamespace(depth_offset_mm=350, spatial_shift_px=4, scale_jitter=.12,
                               pixel_dropout=.04, region_dropout_prob=.10)
        common = dict(depth_span_mm=1200, invalid_fill=0)
        relative = training_augmentation(SimpleNamespace(depth_mode="relative", **common), args)
        absolute = training_augmentation(SimpleNamespace(depth_mode="absolute", **common), args)
        self.assertEqual(relative.depth_offset_mm, 0.0)
        self.assertEqual(absolute.depth_offset_mm, 350)
        self.assertEqual((relative.max_shift_px, relative.scale_jitter, relative.pixel_dropout,
                          relative.region_dropout_prob), (4, .12, .04, .10))

    def test_relative_windows_preserve_static_onnx_graph_and_parity(self):
        depth = np.full((32, 2, 54, 42), 2500, dtype=np.uint16)
        background = depth[0].copy()
        depth[5:26, :, 6:48, 8:34] = 1400
        depth[:, 1, 8:11, 8:11] = 0
        window = relative_tensor(depth, (background.astype(np.float32), background > 0), RelativeDepthConfig())
        model = SpatialTemporalClassifier(ModelConfig(32, 4, 16), dropout=.25)
        with TemporaryDirectory() as tmp:
            baseline, relative = (Path(tmp) / name for name in ("absolute.onnx", "relative.onnx"))
            export_onnx(model, baseline, torch.zeros((1, 32, 4, 54, 42)))
            result = export_onnx(model, relative, torch.from_numpy(window[None]))
            self.assertLess(result["max_abs_error"], 1e-5)
            self.assertEqual(result["input_shape"], [1, 32, 4, 54, 42])
            self.assertEqual(onnx.load(baseline).graph, onnx.load(relative).graph)
            print(f"\nRelative ONNX parity max abs diff {result['max_abs_error']:.3g}", flush=True)
