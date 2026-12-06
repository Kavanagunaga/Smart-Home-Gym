from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np
import onnx
import torch

from training.data import DepthAugment
from training.export import export_onnx
from training.model import ModelConfig, SpatialTemporalClassifier, load_checkpoint
from training.preview_aug import stack_sensors


def tof_only(**changes):
    options = dict(depth_span_mm=2700, invalid_fill=1, flip_p=0, jitter_mm=0, depth_offset_mm=0,
                   max_shift_px=0, max_temporal_shift=0, frame_dropout=0)
    options.update(changes)
    return DepthAugment(**options)


def solid_window():
    window = torch.full((32, 4, 54, 42), .5)
    window[:, 1::2] = 1
    return window


def calibrated_scene():
    field = torch.arange(87 * 45).reshape(87, 45) / (87 * 45)
    window = solid_window()
    window[:, 0] = field[:54, :42]
    window[:, 2] = field[33:, 3:]
    return field, window


class ToFAugmentationTests(unittest.TestCase):
    def assert_fill(self, window, fill):
        masks = window[:, 1::2]
        self.assertEqual(set(masks.unique().tolist()), {0., 1.})
        self.assertTrue((window[:, 0::2][masks == 0] == fill).all())

    def test_scale_keeps_the_two_views_aligned_across_the_overlap(self):
        field, window = calibrated_scene()
        augment = tof_only(scale_jitter=.12)
        # Search for a reproducible shrink so the test also exercises padding.
        for seed in range(10):
            result = augment(window, torch.Generator().manual_seed(seed))
            if (result[:, 1::2] == 0).any():
                break
        self.assert_fill(result, 1)
        self.assertFalse(torch.equal(result, window))
        torch.testing.assert_close(result, result[:1].expand_as(result))
        common = (result[:, 1, 33:, 3:] == 1) & (result[:, 3, :21, :-3] == 1)
        self.assertTrue(common.any())
        self.assertTrue(torch.isin(result[:, 0::2][result[:, 1::2] == 1], field).all())
        torch.testing.assert_close(result[:, 0, 33:, 3:][common], result[:, 2, :21, :-3][common], rtol=0, atol=0)
        torch.testing.assert_close(result[:, 0, 43, 22], window[:, 0, 43, 22], rtol=0, atol=0)
        torch.testing.assert_close(result[:, 2, 10, 19], window[:, 2, 10, 19], rtol=0, atol=0)

    def test_calibrated_scale_and_signed_translation_preserve_seam_and_padding(self):
        _, window = calibrated_scene()
        # The first two preview rows at seed 172 include both shift directions.
        for flip in (False, True):
            augment = tof_only(scale_jitter=.12, max_shift_px=4, flip_p=float(flip))
            cols_a, cols_b = (slice(None, -3), slice(3, None)) if flip else (slice(3, None), slice(None, -3))
            for seed, dy, dx, left, right in ((172, 4, 4, 4, 0), (173, -3, -1, 0, 2)):
                with self.subTest(dx=dx, flip=flip):
                    changed, spatial = augment.apply(window, torch.Generator().manual_seed(seed))
                    self.assertEqual((spatial.dy, spatial.dx, spatial.flipped), (dy, dx, flip))
                    self.assertNotEqual(spatial.scale, 1)
                    self.assert_fill(changed, 1)
                    expected_native = torch.zeros(42)
                    expected_native[left:42 - right] = 1
                    torch.testing.assert_close(changed[:, 1, 42], expected_native.expand(32, -1))
                    torch.testing.assert_close(changed[:, 3, 9], expected_native.expand(32, -1))
                    a, b = changed[:, :2, 33:, cols_a], changed[:, 2:, :21, cols_b]
                    common = (a[:, 1] == 1) & (b[:, 1] == 1)
                    self.assertGreater(int(common.sum()), 32 * 15 * 30)
                    torch.testing.assert_close(a[:, 0][common], b[:, 0][common], rtol=0, atol=0)
                    stack = stack_sensors(changed, (0, 15, 31), spatial, invalid_fill=1)
                    expected_preview = np.zeros(39)
                    expected_preview[left:39 - right] = 1
                    for row in (42, 43):
                        np.testing.assert_array_equal(stack[:, 1, row], np.tile(expected_preview, (3, 1)))
                        self.assertTrue((stack[:, 0, row, expected_preview == 0] == 1).all())

    def test_pixel_dropout_is_sampled_once_for_the_window(self):
        original = solid_window()
        for fill in (0, 1):
            with self.subTest(fill=fill):
                after = tof_only(pixel_dropout=.04, invalid_fill=fill)(original, torch.Generator().manual_seed(9))
                self.assert_fill(after, fill)
                torch.testing.assert_close(after, after[:1].expand_as(after))
                self.assertAlmostEqual((after[:, 1::2] == 0).float().mean().item(), .04, delta=.015)
                self.assertTrue((after[:, 0::2][after[:, 1::2] == 1] == .5).all())
        self.assertTrue((original[:, 1::2] == 1).all())

    def test_region_dropout_is_one_patch_over_a_short_contiguous_span(self):
        original = solid_window()
        augment = tof_only(region_dropout_prob=.10, invalid_fill=0)
        for seed in range(64):
            after = augment(original, torch.Generator().manual_seed(seed))
            if (after[:, 1::2] == 0).any():
                break
        self.assert_fill(after, 0)
        t, sensor, y, x = torch.nonzero(after[:, 1::2] == 0, as_tuple=True)
        self.assertEqual(len(sensor.unique()), 1)
        n_frames = int(t.max() - t.min()) + 1
        side = int(y.max() - y.min()) + 1
        self.assertIn(n_frames, range(2, 7))
        self.assertIn(side, (2, 3))
        self.assertEqual(side, int(x.max() - x.min()) + 1)
        self.assertEqual(len(t), n_frames * side**2)

    def test_larger_window_offset_and_shift_are_shared(self):
        original = solid_window()
        original[:, 1::2, :2] = 0
        original[:, 0::2, :2] = 1
        augment = tof_only(depth_offset_mm=350, max_shift_px=4)
        after = augment(original, torch.Generator().manual_seed(7))
        self.assert_fill(after, 1)
        self.assertFalse(torch.equal(after[:, 1::2], original[:, 1::2]))
        torch.testing.assert_close(after[:, 0:2], after[:, 2:4])
        torch.testing.assert_close(after, after[:1].expand_as(after))
        valid_depths = after[:, 0::2][after[:, 1::2] == 1]
        self.assertGreater(abs(valid_depths[0].item() - .5), 0)
        self.assertLessEqual(abs(valid_depths[0].item() - .5), 350 / 2700 + 1e-6)


class HeadDropoutTests(unittest.TestCase):
    def test_dropout_changes_only_training_and_preserves_the_exported_graph(self):
        torch.manual_seed(4)
        config = ModelConfig(32, 4, 16)
        baseline = SpatialTemporalClassifier(config).eval()
        model = SpatialTemporalClassifier(config, dropout=.25)
        model.load_state_dict(baseline.state_dict())
        examples = torch.rand(2, *config.input_shape[1:])
        with torch.inference_mode():
            self.assertFalse(torch.equal(model(examples), model(examples)))
            model.load_state_dict(baseline.state_dict())
            model.eval()
            torch.testing.assert_close(model(examples), baseline(examples), rtol=0, atol=0)
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            ref, target = root / "baseline.onnx", root / "dropout.onnx"
            export_onnx(baseline, ref, examples)
            report = export_onnx(model.train(), target, examples)
            self.assertLess(report["max_abs_error"], 1e-5)
            self.assertEqual(report["input_shape"], [1, 32, 4, 54, 42])
            self.assertEqual(onnx.load(ref).graph, onnx.load(target).graph)
            print(f"\nDropout .25 ONNX parity max abs diff {report['max_abs_error']:.3g}", flush=True)

    def test_checkpoint_loads_old_and_new_dropout_settings(self):
        config = ModelConfig(32, 4, 16)
        model = SpatialTemporalClassifier(config)
        base = {"model_config": vars(config), "model_state": model.state_dict()}
        with TemporaryDirectory() as tmp:
            path = Path(tmp) / "best.pt"
            torch.save(base, path)
            loaded, _ = load_checkpoint(path)
            self.assertEqual(loaded.dropout.p, 0.)
            torch.save(dict(base, dropout=.25), path)
            loaded, _ = load_checkpoint(path)
            self.assertEqual(loaded.dropout.p, .25)
            self.assertFalse(loaded.training)
