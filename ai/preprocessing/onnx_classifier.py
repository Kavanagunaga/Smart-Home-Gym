"""Run the FP32 ONNX classifier and smooth live predictions causally."""

from collections import deque
from dataclasses import dataclass
import json
from pathlib import Path
from time import perf_counter

import numpy as np

from .align import PORTRAIT_SHAPE
from .stitched_input import STITCHED_INPUT_KEY, STITCHED_MASK, StitchedInput

CPU = "CPUExecutionProvider"
CUDA = "CUDAExecutionProvider"


@dataclass(frozen=True)
class WindowPrediction:
    raw_prediction: int
    smoothed_prediction: int
    confidence: float
    top3: tuple[tuple[int, float], ...]
    inference_ms: float


class CausalWindowSmoother:
    def __init__(self, window_size=3, num_classes=16):
        if window_size < 1 or num_classes < 1:
            raise ValueError("window size and number of classes must be positive")
        self.num_classes = num_classes
        self._scores = deque(maxlen=window_size)

    def reset(self):
        self._scores.clear()

    def update(self, logits, inference_ms=0.0):
        scores = np.asarray(logits, dtype=np.float64)
        if scores.shape != (self.num_classes,) or not np.isfinite(scores).all():
            raise ValueError(f"expected {self.num_classes} finite logits")
        exp = np.exp(scores - scores.max())
        probs = exp / exp.sum()
        self._scores.append(probs)
        mean = np.mean(self._scores, axis=0)
        top = np.argsort(-mean, kind="stable")[:3]
        return WindowPrediction(int(probs.argmax()), int(top[0]), float(mean[top[0]]),
                                tuple((int(i), float(mean[i])) for i in top), inference_ms)


class OnnxClassifier:
    """A static-shape ONNX Runtime session with manifest-defined class indices."""

    def __init__(self, model_path, manifest_path, provider="auto"):
        if provider not in ("auto", "cpu", "cuda"):
            raise ValueError("provider must be auto, cpu, or cuda")
        import onnxruntime as ort

        manifest = json.loads(Path(manifest_path).read_text())
        labels = manifest["class_labels"]
        if not labels or any(type(i) is not int for i in labels.values()) or sorted(labels.values()) != list(range(len(labels))):
            raise ValueError("manifest class_labels must map class names to consecutive indices")
        self.labels = tuple(sorted(labels, key=labels.__getitem__))
        self.input_shape = (1, manifest["window_frames"], 4, *PORTRAIT_SHAPE)
        self.output_shape = (1, len(self.labels))
        providers = [CPU]
        if provider != "cpu" and CUDA in ort.get_available_providers():
            providers.insert(0, CUDA)
        options = ort.SessionOptions()
        options.intra_op_num_threads = 2
        options.add_session_config_entry("session.intra_op.allow_spinning", "0")
        self._session = ort.InferenceSession(str(model_path), sess_options=options, providers=providers)
        metadata = self._session.get_modelmeta().custom_metadata_map.get(STITCHED_INPUT_KEY)
        self.motion_stride = 0
        if manifest.get("representation") == STITCHED_MASK:
            spec = StitchedInput.from_manifest(manifest).match(json.loads(metadata) if metadata is not None else None)
            self.input_shape = spec.shape
            self.motion_stride = spec.motion_stride
        elif metadata is not None:
            raise ValueError("a stitched ONNX model requires a stitched_mask manifest")
        inputs, outputs = self._session.get_inputs(), self._session.get_outputs()
        if (len(inputs) != 1 or tuple(inputs[0].shape) != self.input_shape or inputs[0].type != "tensor(float)"
                or len(outputs) != 1 or tuple(outputs[0].shape) != self.output_shape
                or outputs[0].type != "tensor(float)"):
            raise ValueError(f"model must take float32 {self.input_shape} and return float32 {self.output_shape}")
        self._input_name = inputs[0].name
        self._output_name = outputs[0].name

    @property
    def provider(self):
        return self._session.get_providers()[0]

    def run(self, window):
        if window.shape != self.input_shape or window.dtype != np.float32:
            raise ValueError(f"expected a float32 window shaped {self.input_shape}")
        start = perf_counter()
        logits, = self._session.run([self._output_name], {self._input_name: window})
        return logits, (perf_counter() - start) * 1000

    def describe(self, prediction):
        return {
            "raw_prediction": self.labels[prediction.raw_prediction],
            "smoothed_prediction": self.labels[prediction.smoothed_prediction],
            "confidence": prediction.confidence,
            "top3": [{"label": self.labels[i], "probability": prob} for i, prob in prediction.top3],
            "inference_ms": prediction.inference_ms,
        }
