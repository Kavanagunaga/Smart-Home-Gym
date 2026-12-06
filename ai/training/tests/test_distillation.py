from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np
import onnx
import torch
from torch import nn

from preprocessing.motion import append_motion_channels
from training.data import WindowDataset, WindowFile
from training.evaluate import run_epoch
from training.export import export_onnx
from training.losses import distillation_loss
from training.model import ModelConfig, SpatialTemporalClassifier, model_cost


class DistillationTests(unittest.TestCase):
    def test_kl_uses_teacher_as_target_and_squares_temperature(self):
        student = torch.tensor([[1., 2., -1.], [-1., 2., 0.]], requires_grad=True)
        teacher = torch.tensor([[3., 0., -2.], [1., .5, 0.]], requires_grad=True)
        temperature = 2.
        p = (teacher / temperature).softmax(dim=1)
        q = (student / temperature).softmax(dim=1)
        expected = (p * (p.log() - q.log())).sum(dim=1).mean() * 4
        loss = distillation_loss(student, teacher, temperature)
        torch.testing.assert_close(loss, expected)
        loss.backward()
        self.assertTrue(torch.isfinite(student.grad).all())
        self.assertIsNone(teacher.grad)

    def test_loader_slices_student_channels_and_recomputes_motion_after_augmentation(self):
        base = np.ones((32, 4, 54, 42), dtype=np.float32)
        base[:, 0::2] = np.arange(32, dtype=np.float32)[:, None, None, None] / 32
        privileged = append_motion_channels(base)
        with TemporaryDirectory() as tmp:
            for width in (4, 6):
                file = Path(tmp) / f"windows_{width}.npy"
                np.save(file, privileged[None, :, :width])
                sources = [WindowFile("p1/squat/take", file, 0, 1)]
                student, _ = WindowDataset(sources, 1, None)[0]
                teacher, _ = WindowDataset(sources, 1, None, motion_channels=True)[0]
                flipped, _ = WindowDataset(sources, 1, lambda w: w.flip(0), motion_channels=True)[0]
                np.testing.assert_array_equal(student, base)
                np.testing.assert_array_equal(teacher, privileged)
                np.testing.assert_array_equal(flipped, append_motion_channels(base[::-1]))

    def test_kd_trains_only_student_and_exports_four_channel_classifier(self):
        torch.manual_seed(4)
        student = SpatialTemporalClassifier(ModelConfig(32, 4, 16))
        teacher = SpatialTemporalClassifier(ModelConfig(32, 6, 16))
        optimizer = torch.optim.AdamW(student.parameters(), lr=.001)
        windows = torch.rand(4, 32, 6, 54, 42)
        labels = torch.arange(4)
        before = {name: param.clone() for name, param in teacher.state_dict().items()}
        metrics, _ = run_epoch(student, [(windows, labels)], nn.CrossEntropyLoss(weight=torch.ones(16)),
                               [str(i) for i in range(16)], torch.device("cpu"), optimizer,
                               teacher=teacher, kd_alpha=.5, kd_temp=2.)
        self.assertAlmostEqual(metrics["loss"], .5 * metrics["ce_loss"] + .5 * metrics["kd_loss"])
        self.assertGreater(metrics["kd_loss"], 0.)
        self.assertFalse(teacher.training)
        self.assertTrue(all(p.grad is None for p in teacher.parameters()))
        self.assertTrue(all(torch.equal(before[key], value) for key, value in teacher.state_dict().items()))
        self.assertEqual(model_cost(student)[0], 75_360)
        with TemporaryDirectory() as tmp:
            target = Path(tmp) / "model.onnx"
            with self.assertRaisesRegex(ValueError, "six-channel motion teacher"):
                export_onnx(teacher, target)
            self.assertFalse(target.exists())
            report = export_onnx(student, target, windows[:2, :, :4].contiguous())
            self.assertEqual(report["input_shape"], [1, 32, 4, 54, 42])
            self.assertLess(report["max_abs_error"], 1e-5)
            self.assertEqual(len(onnx.load(target).graph.node), 28)
            print(f"\nKD student ONNX parity max abs diff {report['max_abs_error']:.3g}", flush=True)
