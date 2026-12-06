from collections import Counter, defaultdict
from itertools import accumulate
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import onnx
import torch
from torch import nn

from training.data import WindowFile
from training.evaluate import run_epoch
from training.export import export_onnx
from training.losses import SupConLoss, cross_subject_positives, cross_subject_supcon
from training.model import ModelConfig, SpatialTemporalClassifier, model_cost
from training.sampling import SubjectBalancedBatchSampler


class BalancedBatchTests(unittest.TestCase):
    def test_targets_four_classes_four_subjects_two_windows(self):
        files = [WindowFile(f"p{person}/class{label}/take{take}", Path("unused.npy"), label, 12)
                 for label in range(4) for person in range(5)
                 for take in range(2 if person < 2 else 1)]
        sampler = SubjectBalancedBatchSampler(files, batch_size=32, minimum_gap=4, seed=9)
        batches = list(sampler)
        self.assertEqual(len(batches), len(sampler))
        self.assertEqual(batches, list(SubjectBalancedBatchSampler(files, 32, minimum_gap=4, seed=9)))
        ends = tuple(accumulate(file.windows for file in files))
        for batch in batches:
            self.assertEqual(len(set(batch)), 32)
            windows = defaultdict(list)
            for index in batch:
                take = next(i for i, end in enumerate(ends) if index < end)
                file = files[take]
                windows[file.label, file.person].append((take, index))
            self.assertEqual(Counter(label for label, _ in windows), dict.fromkeys(range(4), 4))
            for (_, person), ((take_a, index_a), (take_b, index_b)) in windows.items():
                if person in ("p0", "p1"):
                    self.assertNotEqual(take_a, take_b)
                else:
                    self.assertEqual(take_a, take_b)
                    self.assertGreaterEqual(abs(index_a - index_b), 4)

    def test_sparse_classes_fill_a_batch_with_distinct_windows_when_possible(self):
        files = [WindowFile("p0/idle_background/take", Path("unused.npy"), 0, 12),
                 WindowFile("p1/squat/take", Path("unused.npy"), 1, 1),
                 WindowFile("p2/squat/take", Path("unused.npy"), 1, 8),
                 WindowFile("p3/squat/take", Path("unused.npy"), 1, 12)]
        sampler = SubjectBalancedBatchSampler(files, 32, minimum_gap=4, seed=42)
        batch = next(iter(sampler))
        self.assertEqual(len(batch), 32)
        self.assertEqual(len(set(i for i in batch if i < 12)), 12)
        self.assertIn(12, batch)  # Keep the subject with only one window.
        self.assertEqual(len(set(i for i in batch if i >= 12)), 16)


class SupConLossTests(unittest.TestCase):
    def test_preferences_fallback_and_manual_log_softmax(self):
        labels = torch.tensor([0, 0, 0, 0, 1, 1, 1, 2])
        subjects = torch.tensor([0, 0, 1, 0, 4, 4, 4, 5])
        sessions = torch.tensor([10, 10, 11, 12, 20, 20, 21, 30])
        expected = [[2], [2], [0, 1, 3], [2], [6], [6], [4, 5], []]
        mask = cross_subject_positives(labels, subjects, sessions)
        self.assertEqual([row.nonzero().flatten().tolist() for row in mask], expected)
        self.assertFalse(mask[sessions[:, None] == sessions].any())

        projection = torch.randn(8, 64, generator=torch.Generator().manual_seed(23), requires_grad=True)
        normalized = nn.functional.normalize(projection, dim=1)
        logits = normalized @ normalized.T / .07
        expected_loss = torch.stack([
            logits[i, [j for j in range(8) if j != i]].logsumexp(0) - logits[i, positives].mean()
            for i, positives in enumerate(expected) if positives
        ]).mean()
        actual = cross_subject_supcon(projection, labels, subjects, sessions, temperature=.07)
        torch.testing.assert_close(actual, expected_loss)
        actual.backward()
        self.assertTrue(torch.isfinite(projection.grad).all())
        self.assertGreater(float(projection.grad.abs().sum()), 0)

    def test_no_positive_is_differentiable_zero(self):
        for count in (1, 3):
            with self.subTest(count=count):
                embedding = torch.randn(count, 64, requires_grad=True)
                ids = torch.zeros(count, dtype=torch.long)
                loss = cross_subject_supcon(embedding, ids, ids, ids, temperature=.07)
                self.assertEqual(loss.item(), 0.)
                loss.backward()
                self.assertTrue((embedding.grad == 0).all())


class SupConExportTests(unittest.TestCase):
    def test_supcon_training_updates_projection_and_exports_only_classifier(self):
        torch.manual_seed(4)
        model = SpatialTemporalClassifier(ModelConfig(32, 4, 16), dropout=.25)
        supcon = SupConLoss(model.head.in_features, temperature=.07)
        optimizer = torch.optim.SGD([*model.parameters(), *supcon.parameters()], lr=.01)
        windows = torch.rand((6, 32, 4, 54, 42))
        labels = torch.tensor([0, 0, 0, 0, 1, 1])
        subjects = torch.tensor([0, 0, 1, 1, 2, 2])
        sessions = torch.tensor([0, 0, 1, 1, 2, 2])
        before = [parameter.detach().clone() for parameter in supcon.parameters()]
        metrics, _ = run_epoch(model, [(windows, labels, subjects, sessions)],
                               nn.CrossEntropyLoss(weight=torch.ones(16)), [str(i) for i in range(16)],
                               torch.device("cpu"), optimizer, supcon=supcon, supcon_weight=.25)
        self.assertGreater(metrics["supcon_loss"], 0)
        self.assertAlmostEqual(metrics["loss"], metrics["ce_loss"] + .25 * metrics["supcon_loss"])
        self.assertTrue(any(not torch.equal(old, new) for old, new in zip(before, supcon.parameters())))
        self.assertEqual(model_cost(model)[0], 75_360)
        self.assertEqual(model(windows[:1]).shape, (1, 16))
        with TemporaryDirectory() as tmp:
            target = Path(tmp) / "model.onnx"
            report = export_onnx(model, target, windows[:2])
            self.assertEqual(report["input_shape"], [1, 32, 4, 54, 42])
            self.assertLess(report["max_abs_error"], 1e-5)
            graph = onnx.load(target).graph
            self.assertEqual(sum(node.op_type == "Gemm" for node in graph.node), 1)
            self.assertFalse(any("project" in node.name.lower() for node in graph.node))
            self.assertEqual(len(graph.node), 28)
            print(f"\nSupCon ONNX parity max abs diff {report['max_abs_error']:.3g}", flush=True)
