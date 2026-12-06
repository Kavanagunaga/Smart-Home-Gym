import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import onnx
import torch

from preprocessing.align import StitchGeometry
from preprocessing.stitched_input import STITCHED_INPUT_KEY, StitchedInput
from training.data import DepthAugment
from training.ema import WeightEMA
from training.export import export_onnx
from training.model import ModelConfig, SpatialTemporalClassifier


class StitchedTrainingTests(unittest.TestCase):
    def test_ema_averages_parameters_and_copies_batchnorm(self):
        model = SpatialTemporalClassifier(ModelConfig(32, 2, 16, height=86, width=39))
        ema = WeightEMA(model, .99)
        initial = model.head.weight.detach().clone()
        with torch.no_grad():
            model.head.weight.add_(2.)
            model.spatial[1][1].running_mean.fill_(3)
            model.spatial[1][1].num_batches_tracked.fill_(7)
        ema.update(model)
        torch.testing.assert_close(ema.model.head.weight, initial + .02)
        self.assertFalse(ema.model.training)
        self.assertFalse(any(p.requires_grad for p in ema.model.parameters()))
        self.assertTrue(torch.equal(ema.model.spatial[1][1].running_mean, model.spatial[1][1].running_mean))
        self.assertEqual(ema.model.spatial[1][1].num_batches_tracked.item(), 7)

    def test_stitched_augmentation_keeps_binary_masks_and_invalid_fill(self):
        change = DepthAugment(depth_span_mm=2700, invalid_fill=1, flip_p=1., scale_jitter=.12,
                              max_shift_px=4, pixel_dropout=.04, region_dropout_prob=1.)
        window = torch.empty((32, 2, 86, 39))
        window[:, 0].fill_(.5)
        window[:, 1].fill_(1.)
        after = change(window, torch.Generator().manual_seed(0))
        self.assertEqual(after.shape, window.shape)
        self.assertEqual(set(after[:, 1].unique().tolist()), {0., 1.})
        self.assertTrue((after[:, 0][after[:, 1] == 0] == 1).all())

    def test_repeatable_static_onnx_for_both_stitched_contracts(self):
        for channels in (2, 3):
            with self.subTest(channels=channels), TemporaryDirectory() as tmp:
                model = SpatialTemporalClassifier(ModelConfig(32, channels, 16, height=86, width=39))
                ema = WeightEMA(model, .99)
                window = torch.rand((1, 32, channels, 86, 39), generator=torch.Generator().manual_seed(31))
                first, second = (Path(tmp) / name for name in ("first.onnx", "second.onnx"))
                stride = 6 if channels == 3 else 0
                spec = StitchedInput(32, StitchGeometry(22, 3, "depth_gated_blend"), stride)
                report = export_onnx(ema.model, first, window, stitched_input=spec.as_metadata())
                export_onnx(ema.model, second, window, stitched_input=spec.as_metadata())
                self.assertEqual(report["input_shape"], [1, 32, channels, 86, 39])
                self.assertLess(report["max_abs_error"], 1e-5)
                first_export = onnx.load(first)
                self.assertEqual(first_export.opset_import[0].version, 17)
                self.assertEqual(first_export.graph, onnx.load(second).graph)
                published = next(item.value for item in first_export.metadata_props if item.key == STITCHED_INPUT_KEY)
                self.assertEqual(spec.match(json.loads(published)), spec)
                wrong_geometry = StitchedInput(32, StitchGeometry(22, -3, "depth_gated_blend"))
                with self.assertRaisesRegex(ValueError, "geometry differs"):
                    wrong_geometry.match(json.loads(published))
                print(f"\nStitched C={channels} ONNX max abs diff {report['max_abs_error']:.3g}", flush=True)
