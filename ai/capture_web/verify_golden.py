"""Run the shipped production golden vector with CPU ONNX Runtime."""

import re
import zlib

import numpy as np

from preprocessing.onnx_classifier import OnnxClassifier

from .server import PRODUCTION


def main():
    dryrun = PRODUCTION / "int8_dryrun"
    golden = dryrun / "golden_vector"
    blob = (golden / "golden_input_s8.bin").read_bytes()
    header = (golden / "golden_expected.h").read_text()
    expected_crc = int(re.search(r"GOLDEN_INPUT_CRC32 UINT32_C\(0x([0-9A-F]+)\)", header)[1], 16)
    expected_idx = int(re.search(r"expected_class_idx = (\d+)U", header)[1])
    reference = np.array([float.fromhex(word.strip().removesuffix("f")) for word in
                          re.search(r"expected_logits_f32\[16\] = \{([^}]+)\}", header)[1].split(",")])
    classifier = OnnxClassifier(dryrun / "model_int8_qdq.onnx", PRODUCTION / "manifest_snapshot.json", "cpu")
    crc = zlib.crc32(blob)
    if crc != expected_crc or len(blob) != np.prod(classifier.input_shape):
        raise SystemExit(f"Golden input CRC or size mismatch (CRC32 {crc:08X}, {len(blob)} bytes)")
    # The firmware receives int8 with scale 1/255 and zero point -128.
    # The exported QDQ graph takes the corresponding float32 values.
    depth = ((np.frombuffer(blob, dtype=np.int8).astype(np.float32) + 128) *
             np.float32(1 / 255)).reshape(classifier.input_shape)
    logits, ms = classifier.run(depth)
    top = int(logits[0].argmax())
    max_error = float(np.max(np.abs(logits[0] - reference)))
    print(f"CRC32 {crc:08X}, input {depth.shape}, top-1 {top}:{classifier.labels[top]}, "
          f"max logit error {max_error:.7g}, {ms:.2f} ms on CPU")
    if top != expected_idx or not max_error <= 1e-5:
        raise SystemExit("ONNX golden-vector verification failed")


if __name__ == "__main__":
    main()
