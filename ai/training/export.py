"""Export static opset-17 ONNX and compare graph outputs with PyTorch."""

import argparse
import copy
import json
from pathlib import Path

import numpy as np
import onnx
import torch

from preprocessing.motion import TEACHER_CHANNEL_COUNT
from preprocessing.stitched_input import STITCHED_INPUT_KEY

from .model import load_checkpoint

ONNX_OPSET = 17


def export_onnx(model, output, examples=None, *, stitched_input=None):
    """Check FP32 parity on multiple single-window inputs, using ONNX's evaluator as fallback."""
    if model.config.channels == TEACHER_CHANNEL_COUNT:
        raise ValueError("the six-channel motion teacher is for training only. Export the four-channel student.")
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    cpu_model = copy.deepcopy(model).cpu().float().eval()
    cfg = cpu_model.config
    if stitched_input is not None and stitched_input["input_shape"] != list(cfg.input_shape):
        raise ValueError("export model shape does not match its stitched input contract")
    if examples is None:
        examples = torch.rand((3, *cfg.input_shape[1:]), generator=torch.Generator().manual_seed(0))
    examples = examples.detach().cpu().float()
    if examples.ndim != 5 or not len(examples) or tuple(examples.shape[1:]) != cfg.input_shape[1:]:
        raise ValueError(f"parity inputs must have shape (N, {cfg.input_shape[1:]})")
    with torch.inference_mode():
        torch.onnx.export(cpu_model, (examples[:1],), str(output), input_names=["window"],
                          output_names=["logits"], opset_version=ONNX_OPSET, dynamo=False)
    graph = onnx.load(output)
    if stitched_input is not None:
        graph.metadata_props.add(key=STITCHED_INPUT_KEY, value=json.dumps(stitched_input, sort_keys=True))
        onnx.save(graph, output)
    onnx.checker.check_model(graph, full_check=True)
    shape = [dim.dim_value for dim in graph.graph.input[0].type.tensor_type.shape.dim]
    if shape != list(cfg.input_shape):
        raise ValueError(f"exported input shape is not static: {shape}")
    logits_shape = [dim.dim_value for dim in graph.graph.output[0].type.tensor_type.shape.dim]
    if logits_shape != [1, cfg.classes]:
        raise ValueError(f"exported logits shape is not static: {logits_shape}")

    try:
        import onnxruntime as ort
    except ImportError:
        from onnx.reference import ReferenceEvaluator

        runner = ReferenceEvaluator(graph)
        backend = "onnx.reference.ReferenceEvaluator"
    else:
        options = ort.SessionOptions()
        options.intra_op_num_threads = 1
        options.inter_op_num_threads = 1
        runner = ort.InferenceSession(str(output), sess_options=options, providers=["CPUExecutionProvider"])
        backend = "onnxruntime.CPUExecutionProvider"

    max_error = 0.0
    with torch.inference_mode():
        for example in examples.split(1):
            expected = cpu_model(example).numpy()
            actual, = runner.run(["logits"], {"window": example.numpy()})
            np.testing.assert_allclose(actual, expected, rtol=1e-4, atol=1e-5)
            max_error = max(max_error, float(np.max(np.abs(actual - expected))))
    if stitched_input is not None and max_error >= 5e-5:
        raise ValueError(f"stitched ONNX parity requires maximum absolute error below 5e-5, got {max_error:.3g}")
    return {"backend": backend, "opset": ONNX_OPSET, "input_shape": shape, "examples": len(examples),
            "max_abs_error": max_error, "rtol": 1e-4, "atol": 1e-5,
            "operators": sorted({node.op_type for node in graph.graph.node})}


def save_export(model, output, examples=None, *, stitched_input=None):
    output = Path(output)
    verification = export_onnx(model, output, examples, stitched_input=stitched_input)
    (output.parent / "onnx_verification.json").write_text(json.dumps(verification, indent=2) + "\n",
                                                         encoding="utf-8")
    print(f"ONNX {output} · {verification['backend']} · max absolute error {verification['max_abs_error']:.3g}")
    return verification


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--checkpoint", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    torch.set_num_threads(4)
    model, checkpoint = load_checkpoint(args.checkpoint)
    try:
        save_export(model, args.output, stitched_input=checkpoint.get("stitched_input"))
    except ValueError as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
