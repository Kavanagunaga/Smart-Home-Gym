"""Run ST Edge AI Core and read its STM32N6 execution and memory reports."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from .data import AI_ROOT


def find_stedgeai(executable=None):
    if executable:
        path = shutil.which(str(executable))
    else:
        root = Path(os.environ.get("STEDGEAI_ROOT") or AI_ROOT.parent / "tools/stedgeai-core/4.1").expanduser()
        host = {"win32": "windows", "darwin": "mac"}.get(sys.platform, "linux")
        executable_name = "stedgeai.exe" if host == "windows" else "stedgeai"
        path = shutil.which(str(root / "Utilities" / host / executable_name)) or shutil.which(executable_name)
    if not path:
        raise ValueError("stedgeai is unavailable. Set STEDGEAI_ROOT, add it to PATH, or pass --stedgeai.")
    return Path(path).resolve()


def _nodes_below(nodes):
    for node in nodes:
        yield node
        yield from _nodes_below(node.get("subgraph_nodes", []))


def parse_report(text, compiler_info):
    """Use text for epoch totals and compiler JSON for exact scheduled layer names."""
    def read_number(pattern):
        match = re.search(pattern, text, re.MULTILINE)
        if not match:
            raise ValueError(f"ST report field missing: {pattern}")
        return int(match[1].replace(",", ""))

    epochs = {
        "hardware": read_number(r"^>> pure hardware \(HW or EC\) epochs\s+([\d,]+)"),
        "hybrid": read_number(r"^>> hybrid epochs \(using both software and hardware\)\s+([\d,]+)"),
        "software": read_number(r"^>> pure software \(SW\) epochs\s+([\d,]+)"),
        "total": read_number(r"^Total number of epochs\s+([\d,]+)"),
    }
    if sum(epochs[key] for key in ("hardware", "hybrid", "software")) != epochs["total"]:
        raise ValueError("ST execution epoch totals do not match")
    epoch_rows = re.findall(r"^\|\s*(epoch_\d+)\s*\|\s*(Hybrid|SW)\s*\|\s*([^|]+?)\s*\|", text, re.MULTILINE)
    counts = {"Hybrid": epochs["hybrid"], "SW": epochs["software"]}
    if any(sum(kind == tag for _, kind, _ in epoch_rows) != count for tag, count in counts.items()):
        raise ValueError("ST epoch table does not match the software and hybrid counts")
    scheduled = {node["name"]: node for graph in compiler_info["graphs"] for node in _nodes_below(graph["nodes"])}
    non_hardware = []
    for name, kind, detail in epoch_rows:
        epoch = scheduled.get(name)
        if not epoch or not epoch.get("subgraph_nodes"):
            raise ValueError(f"missing compiler nodes for {name}")
        layers = [{"name": node["name"], "op_type": node["type"], "mapping": node["mapping"]}
                  for node in _nodes_below(epoch["subgraph_nodes"])
                  if node.get("type") and not node.get("subgraph_nodes")]
        if not layers:
            raise ValueError(f"missing compiler layer names for {name}")
        non_hardware.append({"epoch": name, "kind": "hybrid" if kind == "Hybrid" else "software",
                             "detail": detail, "layers": layers})

    memory = compiler_info["memory_footprint"]
    result = {
        "macc": read_number(r"^model:\s+macc=([\d,]+)"),
        "activations_bytes": memory["activations"],
        "weights_bytes": memory["weights"],
        "epochs": epochs,
        "non_hardware_epochs": non_hardware,
    }
    # Analyze normally includes a final memory summary with runtime overhead.
    # Generate may omit it when runtime code-size measurement is disabled.
    summary = text.rsplit("Summary - target/series=", 1)[-1]
    totals = re.search(r"^\s*TOTAL\s+([\d,]+)\s+([\d,]+)\s*$", summary, re.MULTILINE)
    if totals:
        result["total_flash_bytes"], result["total_ram_bytes"] = (int(value.replace(",", "")) for value in totals.groups())
    return result


def run_stedgeai(executable, model, output):
    """Keep tool workspaces, raw logs and generated C in the dry-run directory."""
    report = {"binary": str(executable), "version": subprocess.check_output(
        [executable, "--version"], text=True, cwd=output).splitlines()[0], "target": "stm32n6"}
    for command, folder in (("analyze", "analyze"), ("generate", "generated_c")):
        destination = output / folder
        args = [str(executable), command, "-m", str(model), "--target", "stm32n6", "--st-neural-art",
                "-o", str(destination), "--workspace", str(output / "workspace" / command)]
        log_path = output / f"{command}.log"
        with log_path.open("w", encoding="utf-8") as log:
            result = subprocess.run(args, cwd=output, stdout=log, stderr=subprocess.STDOUT, check=False)
        if result.returncode:
            raise ValueError(f"stedgeai {command} failed ({result.returncode}). See {log_path}")
        raw_report = destination / f"network_{command}_report.txt"
        info = json.loads((destination / "network_c_info.json").read_text(encoding="utf-8"))
        report[command] = {
            **parse_report(raw_report.read_text(encoding="utf-8"), info),
            "command": args,
            "compiler_report": str(raw_report.relative_to(output)),
        }
    if not (output / "generated_c/network.c").is_file():
        raise ValueError("stedgeai generate completed without network.c")
    return report


def graph_assessment(summary):
    """Explain what is and is not a numerically exact change for the scheduled fallback layers."""
    observations = {
        "Transpose": (
            "The frame-tile transpose is a permutation. Packing that layout before the model can remove it "
            "without changing values, but changes the NPU input contract and still performs the layout work. "
            "A weight fold cannot remove this frame/channel reorder through the spatial pool."
        ),
        "AveragePool": (
            "This pool runs before the first activation quantizer and stays FP32. Keeping the same kernel and "
            "moving the quantization boundary before the pool can enable INT8 pooling, but changes the rounding "
            "order and requires a new accuracy comparison."
        ),
        "QuantizeLinear": (
            "This layer converts the FP32 stem activation to INT8. Supplying the exact quantized tensor using "
            "the same scale, zero point and rounding can remove this conversion from the model, but moves the "
            "work to the input producer. Quantizing earlier requires a new parity check."
        ),
    }
    return [{"epoch": epoch["epoch"], "layer": layer["name"], "assessment": observations[layer["op_type"]]}
            for epoch in summary["non_hardware_epochs"] for layer in epoch["layers"]
            if layer["op_type"] in observations]
