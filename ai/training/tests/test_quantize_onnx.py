import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

from training.data import WindowManifest
from training.quantize_onnx import (
    INPUT_SHAPE, StratifiedCalibrationReader, cpu_session, quantize_qdq, summarize_logits,
)
from training.stedgeai_dryrun import parse_report


def fixture_manifest(root, train_counts=(1, 5, 5)):
    classes = ("first", "second", "simple_standing")
    splits = {"train": [], "val": []}
    for split, counts in (("train", train_counts), ("val", (1, 1, 1))):
        for label, count in enumerate(counts):
            name = f"{split}_{label}.npy"
            value = (.20 + label * .14) if split == "train" else .99
            np.save(root / name, np.full((count, *INPUT_SHAPE[1:]), value, dtype=np.float32))
            splits[split].append({"session": f"p{split}/{classes[label]}/take", "class": classes[label],
                                  "label": label, "windows": count, "file": name})
    file = root / "manifest.json"
    file.write_text(json.dumps({
        "representation": "dual", "window_frames": INPUT_SHAPE[1],
        "normalization": {"min_mm": 300, "max_mm": 3000, "invalid_fill": 0, "include_masks": True,
                          "channels": ["A_depth_norm", "A_valid_mask", "B_depth_norm", "B_valid_mask"]},
        "class_labels": dict(zip(classes, range(len(classes)))), "splits": splits,
    }))
    return WindowManifest.load(file)


class CalibrationTests(unittest.TestCase):
    def test_balanced_reader_is_repeatable_and_train_only(self):
        with TemporaryDirectory() as tmp:
            manifest = fixture_manifest(Path(tmp))
            reader = StratifiedCalibrationReader(manifest, 7, "window", seed=9)
            replica = StratifiedCalibrationReader(manifest, 7, "window", seed=9)
            self.assertEqual(reader.samples, replica.samples)
            self.assertEqual(reader.class_counts, {"first": 1, "second": 3, "simple_standing": 3})
            self.assertEqual(len({sample.index for sample in reader.samples}), 7)
            self.assertTrue(all(sample.session.startswith("ptrain/") for sample in reader.samples))
            for batch in reader:
                self.assertEqual(batch["window"].shape, INPUT_SHAPE)
                self.assertLess(float(batch["window"].max()), .9)
            self.assertIsNone(reader.get_next())
            reader.rewind()
            self.assertIsNotNone(reader.get_next())

    def test_real_qdq_graph_preserves_shape_and_fp32_outputs_within_tolerance(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = fixture_manifest(root, (1, 1, 1))
            nodes = [
                helper.make_node("Reshape", ["window", "shape"], ["frames"]),
                helper.make_node("Conv", ["frames", "weights"], ["features"], kernel_shape=[1, 1]),
                helper.make_node("GlobalAveragePool", ["features"], ["pooled"]),
                helper.make_node("Flatten", ["pooled"], ["logits"], axis=1),
            ]
            weights = np.tile(np.array([.008, .016, -.012], dtype=np.float32)[:, None, None, None], (1, 128, 1, 1))
            graph = helper.make_graph(
                nodes, "ptq_test", [helper.make_tensor_value_info("window", TensorProto.FLOAT, INPUT_SHAPE)],
                [helper.make_tensor_value_info("logits", TensorProto.FLOAT, [1, 3])],
                initializer=[numpy_helper.from_array(np.array([1, 128, 54, 42], dtype=np.int64), "shape"),
                             numpy_helper.from_array(weights, "weights")],
            )
            fp32, qdq = root / "fp32.onnx", root / "model_int8_qdq.onnx"
            onnx.save(helper.make_model(graph, opset_imports=[helper.make_opsetid("", 17)], ir_version=8), fp32)
            reader = StratifiedCalibrationReader(manifest, 3, "window")
            quantize_qdq(fp32, root / "preprocessed.onnx", qdq, reader, "minmax")
            self.assertTrue((root / "preprocessed.onnx").is_file())
            operators = {node.op_type for node in onnx.load(qdq).graph.node}
            self.assertTrue({"QuantizeLinear", "DequantizeLinear"} <= operators)
            source, quantized = cpu_session(fp32, 1), cpu_session(qdq, 1)
            self.assertEqual(tuple(quantized.get_inputs()[0].shape), INPUT_SHAPE)
            sample = {"window": np.full(INPUT_SHAPE, .33, dtype=np.float32)}
            np.testing.assert_allclose(quantized.run(None, sample)[0], source.run(None, sample)[0],
                                       rtol=.05, atol=.04)


class QuantMetricsTests(unittest.TestCase):
    def test_excluding_standing_filters_truth_and_keeps_incorrect_predictions(self):
        with TemporaryDirectory() as tmp:
            manifest = fixture_manifest(Path(tmp))
            logits = np.array([[9, 0, 0], [0, 1, 9], [0, 0, 9]], dtype=np.float32)
            metrics = summarize_logits(logits, manifest.splits["val"], manifest.classes)
            self.assertEqual(metrics["accuracy"], 2 / 3)
            self.assertEqual(metrics["window_accuracy_excluding_simple_standing"], .5)
            self.assertEqual(metrics["session_accuracy"], 2 / 3)


class STReportTests(unittest.TestCase):
    def test_epoch_names_come_from_compiler_graph_and_counts_from_text(self):
        text = """model: macc=12,465,408 weights=299,712 activations=-- io=--
Total number of epochs                               15
>> pure software (SW) epochs                          1
>> hybrid epochs (using both software and hardware)   1
>> pure hardware (HW or EC) epochs                   13  (implemented in 3 epoch controller blobs/meta epochs)
| epoch_2              | Hybrid |     Transpose      |
| epoch_5              |   SW   | AveragePool(float) |
"""
        info = {"memory_footprint": {"activations": 1000, "weights": 200}, "graphs": [{"nodes": [
            {"name": "epoch_2", "subgraph_nodes": [
                {"name": "Transpose_4", "type": "Transpose", "mapping": "NODE_SW_LL_HW", "subgraph_nodes": []}
            ]},
            {"name": "epoch_5", "subgraph_nodes": [
                {"name": "AveragePool_6", "type": "AveragePool", "mapping": "NODE_SW_FLOAT", "subgraph_nodes": []}
            ]},
        ]}]}
        parsed = parse_report(text, info)
        self.assertEqual(parsed["epochs"], {"hardware": 13, "hybrid": 1, "software": 1, "total": 15})
        self.assertEqual(parsed["macc"], 12465408)
        self.assertEqual(parsed["activations_bytes"], 1000)
        self.assertEqual(parsed["weights_bytes"], 200)
        self.assertEqual([row["layers"][0]["name"] for row in parsed["non_hardware_epochs"]],
                         ["Transpose_4", "AveragePool_6"])


if __name__ == "__main__":
    unittest.main()
