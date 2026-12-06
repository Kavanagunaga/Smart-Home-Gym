"""Calibrate static INT8 ONNX, score on held-out takes and dry-run STM32N6 C export."""

import argparse
from dataclasses import asdict, dataclass
import hashlib
import json
from pathlib import Path

import numpy as np
import onnx
import onnxruntime as ort
from onnxruntime.quantization import CalibrationDataReader, CalibrationMethod, QuantFormat, QuantType, quantize_static
from onnxruntime.quantization.shape_inference import quant_pre_process

from preprocessing.stitched_input import STITCHED_INPUT_KEY

from .data import DEFAULT_MANIFEST, DEFAULT_REPORT_DIR, WindowManifest
from .evaluate import classification_metrics, session_metrics
from .stedgeai_dryrun import find_stedgeai, graph_assessment, run_stedgeai

INPUT_SHAPE = (1, 32, 4, 54, 42)
DEFAULT_MODEL = DEFAULT_REPORT_DIR / "multiperson_16cls_stable/model.onnx"
CALIBRATION_METHODS = {"minmax": CalibrationMethod.MinMax, "entropy": CalibrationMethod.Entropy,
                       "percentile": CalibrationMethod.Percentile}
F1_DROP_THRESHOLD = .015


@dataclass(frozen=True)
class CalibrationSample:
    index: int
    session: str
    window_index: int
    label: int


class StratifiedCalibrationReader(CalibrationDataReader):
    """Select real, unaugmented training windows without replacement."""

    def __init__(self, manifest, limit, input_name, seed=42, *, motion_stride=0):
        if limit < 1:
            raise ValueError("--cal-samples must be positive")
        self.dataset = manifest.dataset("train", motion_stride=motion_stride)
        self.input_name = input_name
        by_class = [[] for _ in manifest.classes]
        start = 0
        for take in self.dataset.files:
            by_class[take.label].extend(CalibrationSample(start + i, take.session, i, take.label)
                                       for i in range(take.windows))
            start += take.windows

        rng = np.random.default_rng(seed)
        order = rng.permutation(len(by_class))
        quotas = [0] * len(by_class)
        remaining = min(len(self.dataset), limit)
        while remaining:
            for label in order:
                if quotas[label] < len(by_class[label]):
                    quotas[label] += 1
                    remaining -= 1
                    if not remaining:
                        break
        self.samples = tuple(by_class[label][i] for label, quota in enumerate(quotas)
                             for i in rng.choice(len(by_class[label]), size=quota, replace=False))
        self.class_counts = dict(zip(manifest.classes, quotas))
        self.rewind()

    def __len__(self):
        return len(self.samples)

    def rewind(self):
        self.set_range(0, len(self))

    def set_range(self, start_index, end_index):
        self._sample_iter = iter(self.samples[start_index:end_index])

    def get_next(self):
        sample = next(self._sample_iter, None)
        if sample is None:
            return None
        window, _ = self.dataset[sample.index]
        return {self.input_name: window[None].numpy()}


def model_io(path, input_shape=INPUT_SHAPE):
    onnx.checker.check_model(path)
    graph = onnx.load(path).graph
    if len(graph.input) != 1 or len(graph.output) != 1:
        raise ValueError(f"{path}: expected one input tensor and one output tensor")

    def shape(tensor):
        return tuple(dim.dim_value for dim in tensor.type.tensor_type.shape.dim)

    model_input, output = graph.input[0], graph.output[0]
    output_shape = shape(output)
    if shape(model_input) != input_shape or model_input.type.tensor_type.elem_type != onnx.TensorProto.FLOAT:
        raise ValueError(f"{path}: expected static FP32 input {input_shape}, got {shape(model_input)}")
    if (len(output_shape) != 2 or output_shape[0] != 1 or output_shape[1] < 1
            or output.type.tensor_type.elem_type != onnx.TensorProto.FLOAT):
        raise ValueError(f"{path}: expected static FP32 logits (1, classes), got {output_shape}")
    return model_input.name, output.name, output_shape[1]


def quantize_qdq(fp32, preprocessed, qdq, reader, method, *, input_shape=INPUT_SHAPE):
    source_io = model_io(fp32, input_shape)
    quant_pre_process(fp32, preprocessed)
    if model_io(preprocessed, input_shape) != source_io:
        raise ValueError("ONNX preprocessing changed the input or output contract")
    options = {"WeightSymmetric": True, "ActivationSymmetric": False}
    if method != "minmax" and len(reader) > 32:
        # ORT 1.23 can collect histogram ranges in chunks via the same
        # reader range API, limiting retained activation data per collection.
        options["CalibStridedMinMax"] = next(n for n in range(32, 0, -1) if len(reader) % n == 0)
    reader.rewind()
    quantize_static(preprocessed, qdq, reader, quant_format=QuantFormat.QDQ, per_channel=True,
                    weight_type=QuantType.QInt8, activation_type=QuantType.QInt8,
                    calibrate_method=CALIBRATION_METHODS[method], calibration_providers=["CPUExecutionProvider"],
                    extra_options=options)
    metadata = next((item.value for item in onnx.load(fp32).metadata_props if item.key == STITCHED_INPUT_KEY), None)
    if metadata is not None:
        quantized = onnx.load(qdq)
        existing = {item.key: item.value for item in quantized.metadata_props}
        if existing.get(STITCHED_INPUT_KEY) != metadata:
            existing[STITCHED_INPUT_KEY] = metadata
            onnx.helper.set_model_props(quantized, existing)
            onnx.save(quantized, qdq)
    if model_io(qdq, input_shape) != source_io:
        raise ValueError("static QDQ export changed the input or output contract")
    if not {"QuantizeLinear", "DequantizeLinear"} <= {node.op_type for node in onnx.load(qdq).graph.node}:
        raise ValueError("quantization did not produce a QDQ graph")
    return options


def cpu_session(model, threads):
    options = ort.SessionOptions()
    options.intra_op_num_threads = threads
    options.inter_op_num_threads = 1
    return ort.InferenceSession(str(model), sess_options=options, providers=["CPUExecutionProvider"])


def summarize_logits(logits, takes, names):
    targets = np.repeat([take.label for take in takes], [take.windows for take in takes])
    predictions = logits.argmax(axis=1)
    count = len(names)
    confusion = np.bincount(targets * count + predictions, minlength=count * count).reshape(count, count)
    metrics = classification_metrics(confusion, names)
    shifted = logits - logits.max(axis=1, keepdims=True)
    exp = np.exp(shifted)
    metrics.update(session_metrics(exp / exp.sum(axis=1, keepdims=True), takes, names))
    metrics["confusion_matrix"] = confusion.tolist()
    if "simple_standing" in names:
        keep = targets != names.index("simple_standing")
        metrics["non_standing_windows"] = int(keep.sum())
        metrics["window_accuracy_excluding_simple_standing"] = (
            float(np.mean(predictions[keep] == targets[keep])) if keep.any() else None
        )
    return metrics


def compare_models(fp32_model, int8_model, manifest, threads, *, motion_stride=0):
    models = [cpu_session(path, threads) for path in (fp32_model, int8_model)]
    input_names = [model.get_inputs()[0].name for model in models]
    validation = manifest.dataset("val", motion_stride=motion_stride)
    shape = (len(validation), len(manifest.classes))
    fp32, int8 = [np.empty(shape, dtype=np.float32) for _ in models]
    for index in range(len(validation)):
        window, _ = validation[index]
        batch = window[None].numpy()
        for model, input_name, logits in zip(models, input_names, (fp32, int8)):
            logits[index] = model.run(None, {input_name: batch})[0][0]
    return compare_logits(fp32, int8, validation.files, manifest.classes)


def compare_logits(fp32, int8, takes, names):
    if not np.isfinite(fp32).all() or not np.isfinite(int8).all():
        raise ValueError("inference returned non-finite logits")
    metrics = {key: summarize_logits(logits, takes, names) for key, logits in (("fp32", fp32), ("int8", int8))}
    a, b = fp32.astype(np.float64), int8.astype(np.float64)
    a_norm, b_norm = np.linalg.norm(a, axis=1), np.linalg.norm(b, axis=1)
    scale = a_norm * b_norm
    cosine = np.divide(np.sum(a * b, axis=1), scale,
                       out=((a_norm == 0) & (b_norm == 0)).astype(float), where=scale != 0)
    deltas = {}
    for name in names:
        before = metrics["fp32"]["per_class"][name]["f1"]
        after = metrics["int8"]["per_class"][name]["f1"]
        deltas[name] = {"fp32": before, "int8": after, "delta": after - before,
                        "drop_exceeds_threshold": before - after > F1_DROP_THRESHOLD}
    return {
        **metrics,
        "logit_comparison": {"mean_cosine_similarity": float(np.clip(cosine, -1, 1).mean()),
                             "max_abs_error": float(np.abs(a - b).max())},
        "per_class_f1_deltas": deltas, "f1_drop_threshold": F1_DROP_THRESHOLD,
        "classes_over_f1_drop_threshold": [name for name, item in deltas.items() if item["drop_exceeds_threshold"]],
    }


def run(args):
    model = args.model.resolve(strict=True)
    manifest = WindowManifest.load(args.manifest)
    motion_stride = 0
    metadata = next((item.value for item in onnx.load(model).metadata_props if item.key == STITCHED_INPUT_KEY), None)
    if manifest.stitched_input is not None:
        spec = manifest.stitched_input.match(json.loads(metadata) if metadata is not None else None)
        motion_stride = spec.motion_stride
        input_shape = spec.shape
    else:
        if metadata is not None:
            raise ValueError("a stitched ONNX model requires a stitched_mask manifest")
        input_shape = INPUT_SHAPE
    input_name, _, classes = model_io(model, input_shape)
    if classes != len(manifest.classes) or manifest.config_for_motion(motion_stride).input_shape != input_shape:
        raise ValueError("model class count or input shape differs from the manifest")
    run_metadata = model.parent / "run.json"
    if run_metadata.is_file():
        metadata = json.loads(run_metadata.read_text(encoding="utf-8"))
        if (metadata.get("manifest_sha256", manifest.sha256) != manifest.sha256
                or tuple(metadata.get("classes", manifest.classes)) != manifest.classes):
            raise ValueError("the manifest split or class order differs from the trained run")
    stedgeai = find_stedgeai(args.stedgeai)
    reader = StratifiedCalibrationReader(manifest, args.cal_samples, input_name, args.cal_seed,
                                         motion_stride=motion_stride)
    root = model.parent / "int8_dryrun"
    output = args.output_dir.resolve() if args.output_dir else root
    if not output.is_relative_to(root):
        raise ValueError(f"output must be under {root}")
    output.mkdir(parents=True, exist_ok=False)

    int8 = output / "model_int8_qdq.onnx"
    print(f"Calibrating {len(reader)} train windows across {len(reader.class_counts)} classes", flush=True)
    options = quantize_qdq(model, output / "model_fp32_preprocessed.onnx", int8, reader, args.calibration_method,
                           input_shape=input_shape)
    print("Evaluating both ONNX models on the full validation split", flush=True)
    report = compare_models(model, int8, manifest, args.cpu_threads, motion_stride=motion_stride)
    report.update({
        "input_shape": list(input_shape), "motion_stride": motion_stride, "class_order": list(manifest.classes), "manifest": str(manifest.path),
        "manifest_sha256": manifest.sha256, "fp32_model": str(model),
        "fp32_sha256": hashlib.sha256(model.read_bytes()).hexdigest(), "int8_model": int8.name,
        "onnxruntime_version": ort.__version__,
        "calibration": {
            "split": "train", "method": args.calibration_method, "seed": args.cal_seed,
            "samples": len(reader), "class_counts": reader.class_counts, "selected_windows": [
                asdict(sample) for sample in reader.samples
            ],
            "quant_format": "QDQ", "weight_type": "QInt8", "activation_type": "QInt8",
            "per_channel": True, "extra_options": options,
        },
    })
    report_path = output / "quantization_report.json"
    report_path.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"FP32 {report['fp32']['accuracy']:.2%} · INT8 {report['int8']['accuracy']:.2%} · "
          f"logit cosine {report['logit_comparison']['mean_cosine_similarity']:.6f}", flush=True)
    compiler = run_stedgeai(stedgeai, int8, output)
    compiler["graph_assessment"] = graph_assessment(compiler["analyze"])
    (output / "stedgeai_report.json").write_text(json.dumps(compiler, indent=2) + "\n", encoding="utf-8")
    print(f"STM32N6 analyze and C generation complete: {output}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, default=DEFAULT_MODEL)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--output-dir", type=Path, help="Fresh folder under the input model's int8_dryrun directory.")
    parser.add_argument("--cal-samples", type=int, default=320)
    parser.add_argument("--cal-seed", type=int, default=42)
    parser.add_argument("--calibration-method", choices=CALIBRATION_METHODS, default="minmax")
    parser.add_argument("--cpu-threads", type=int, default=2)
    parser.add_argument("--stedgeai", help="Override the ST Edge AI Core executable.")
    args = parser.parse_args()
    if args.cal_samples < 1 or args.cal_seed < 0 or args.cpu_threads < 1:
        parser.error("calibration sample count and thread count must be positive and seed nonnegative")
    try:
        run(args)
    except (OSError, ValueError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
