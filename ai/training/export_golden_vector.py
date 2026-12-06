"""Export one recorded validation window and its production INT8 golden logits."""

import argparse
import json
from pathlib import Path
import zlib

import numpy as np
import onnxruntime as ort

from preprocessing.motion import append_stitched_motion
from preprocessing.preprocess import DepthConfig, stitched_tensor
from preprocessing.stitched_input import STITCHED_INPUT_KEY, StitchedInput
from preprocessing.validate_sessions import load_session


AI = Path(__file__).resolve().parents[1]
RUN = AI / "reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203"
INPUT_SHAPE = (1, 32, 3, 86, 39)
INPUT_SCALE, INPUT_OFFSET = 0.00392156885936856, -128
OUTPUT_SCALE, OUTPUT_OFFSET = 0.0481774881482124, 9


def quantize(values, scale, offset):
    return np.clip(np.rint(values / np.float32(scale)) + offset, -128, 127).astype(np.int8)


def validation_take(manifest, raw_root, session_name):
    for exercise in ("biceps_curl", "squat", None) if not session_name else (None,):
        for record in manifest["splits"]["val"]:
            if exercise is not None and record["class"] != exercise:
                continue
            if session_name and record["session"] != session_name:
                continue
            path = (raw_root / record["session"]).resolve()
            if not path.is_relative_to(raw_root) or not record["window_starts"]:
                continue
            if (path / "frames.npz").is_file() and (path / "metadata.json").is_file():
                return record, path
    raise ValueError("no matching recorded validation take with windows")


def build_window(manifest, spec, raw_root, session_name, window_start):
    record, path = validation_take(manifest, raw_root.resolve(), session_name)
    starts = record["window_starts"]
    start = starts[len(starts) // 2] if window_start is None else window_start
    if start not in starts:
        raise ValueError(f"window start {start} is not listed for {record['session']}")
    session = load_session(path)
    if session.info.exercise != record["class"] or len(session.pairs.a_indices) != record["paired_frames"]:
        raise ValueError(f"recorded take differs from the manifest: {record['session']}")
    end = start + spec.frames
    a, b = session.aligned_depth()
    if end > len(a):
        raise ValueError("window exceeds the paired frames")
    norm = manifest["normalization"]
    config = DepthConfig(norm["min_mm"], norm["max_mm"], norm["invalid_fill"])
    stitched = stitched_tensor(a[start:end], b[start:end], config, geometry=spec.geometry, with_mask=True)
    return append_stitched_motion(stitched, spec.motion_stride)[None], record, start


def export_vector(model, manifest_path, output, raw_root=None, session_name=None, window_start=None):
    manifest = json.loads(manifest_path.read_text())
    if manifest.get("representation") != "stitched_mask" or manifest["background_subtraction"]["enabled"]:
        raise ValueError("expected a stitched_mask manifest with background subtraction disabled")
    labels = {index: label for label, index in manifest["class_labels"].items()}
    if set(labels) != set(range(16)):
        raise ValueError("expected exactly 16 classes with indices 0 through 15")
    options = ort.SessionOptions()
    options.intra_op_num_threads = 1
    runner = ort.InferenceSession(str(model), sess_options=options, providers=["CPUExecutionProvider"])
    input_tensor, = runner.get_inputs()
    output_tensor, = runner.get_outputs()
    metadata = runner.get_modelmeta().custom_metadata_map[STITCHED_INPUT_KEY]
    spec = StitchedInput.from_manifest(manifest).match(json.loads(metadata))
    if (spec.shape != INPUT_SHAPE or tuple(input_tensor.shape) != INPUT_SHAPE
            or input_tensor.type != "tensor(float)" or tuple(output_tensor.shape) != (1, 16)
            or output_tensor.type != "tensor(float)" or spec.motion_stride != 6
            or (spec.geometry.overlap_rows_px, spec.geometry.sensor_b_dx_px, spec.geometry.stitch_blend_mode)
            != (22, 3, "depth_gated_blend")):
        raise ValueError("ONNX input, output, or stitch geometry differs from the production contract")
    window, record, start = build_window(manifest, spec, raw_root or Path(manifest["raw_root"]),
                                         session_name, window_start)
    logits, = runner.run([output_tensor.name], {input_tensor.name: window})
    if not np.isfinite(logits).all():
        raise ValueError("ONNX Runtime returned non-finite logits")

    input_bytes = quantize(window, INPUT_SCALE, INPUT_OFFSET).tobytes(order="C")
    expected = quantize(logits[0], OUTPUT_SCALE, OUTPUT_OFFSET)
    index = int(expected.argmax())
    name = labels[index]
    crc = zlib.crc32(input_bytes)
    output.mkdir(parents=True, exist_ok=True)
    (output / "golden_input_s8.bin").write_bytes(input_bytes)
    ints = ", ".join(str(value) for value in expected.tolist())
    floats = ", ".join(float(value).hex() + "f" for value in logits[0])
    (output / "golden_expected.h").write_text(f"""#ifndef GOLDEN_EXPECTED_H
#define GOLDEN_EXPECTED_H
#include <stdint.h>

/* Validation take {record['session']}, paired frame start {start}. */
#define GOLDEN_INPUT_BYTES {len(input_bytes)}U
#define GOLDEN_INPUT_CRC32 UINT32_C(0x{crc:08X})
#define GOLDEN_OUTPUT_SCALE {OUTPUT_SCALE}f
#define GOLDEN_OUTPUT_OFFSET {OUTPUT_OFFSET}
static const int8_t expected_out_s8[16] = {{ {ints} }};
static const float expected_logits_f32[16] = {{ {floats} }};
static const unsigned expected_class_idx = {index}U;
static const char expected_class_name[] = {json.dumps(name)};
static const char *const golden_class_names[16] = {{
    {", ".join(json.dumps(labels[i]) for i in range(16))}
}};
#endif
""", encoding="utf-8")
    print(f"Validation take {record['session']} frame {start} · {len(input_bytes)} B · CRC32 {crc:08X}")
    print(f"INT8 logits {expected.tolist()} · class {index} {name} · output {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, default=RUN / "int8_dryrun/model_int8_qdq.onnx")
    parser.add_argument("--manifest", type=Path, default=RUN / "manifest_snapshot.json")
    parser.add_argument("--output", type=Path, default=RUN / "int8_dryrun/golden_vector")
    parser.add_argument("--raw-root", type=Path)
    parser.add_argument("--session", help="Validation session path relative to raw_sessions.")
    parser.add_argument("--window-start", type=int, help="Paired frame start from that take's manifest record.")
    args = parser.parse_args()
    export_vector(args.model, args.manifest, args.output, args.raw_root, args.session, args.window_start)


if __name__ == "__main__":
    main()
