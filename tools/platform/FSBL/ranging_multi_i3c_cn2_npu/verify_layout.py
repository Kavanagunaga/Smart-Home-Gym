"""Verify live firmware, Ethernet, heap, history, and Neural-ART reservations."""

import argparse
from pathlib import Path
import subprocess
import importlib.util


path = Path(__file__).resolve().parent.parent / "npu_golden_test/verify_layout.py"
spec = importlib.util.spec_from_file_location("golden_layout", path)
shared = importlib.util.module_from_spec(spec)
spec.loader.exec_module(shared)
require = shared.require
verify = shared.verify


REGIONS = {
    "ETH_DATA": (0x34064000, 0x34082000),
    "HISTORY": (0x34082000, 0x340B8000),
    "WEIGHTS": (0x340B8000, 0x340CE000),
    "ETH_DESC": (0x340CE000, 0x340D0000),
    "STACK": (0x340D0000, 0x34100000),
    "HEAP": (0x34108000, 0x34180000),
    "IMAGE": (0x34180400, 0x341E9D00),
    "TOF_POOL": (0x341E9D00, 0x34200000),
    "ACT": (0x34200000, 0x343C0000),
}
SPECIAL = {
    ".eth_data": "ETH_DATA", ".live_history": "HISTORY", ".npu_weights": "WEIGHTS",
    ".stack": "STACK", ".eth_desc": "ETH_DESC", ".tof_heap": "HEAP", ".tof_float_pool": "TOF_POOL",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("elf", "map", "report"):
        parser.add_argument(f"--{option}", type=Path, required=True)
    for option in ("objdump", "nm"):
        parser.add_argument(f"--{option}", required=True)
    args = parser.parse_args()
    try:
        linked, symbols = verify(args.elf, args.map, args.report, args.objdump, args.nm,
                                 regions=REGIONS, special=SPECIAL,
                                 sizes={".live_history": 214656, ".tof_heap": 491520, ".tof_float_pool": 90720},
                                 strong_symbols=("NPU0_IRQHandler", "stai_network_run", "_sbrk",
                                                 "eth_e1_memory_configure", "npu_live_frame", "npu_live_service",
                                                 "live_tof_buffer_malloc"))
        for part in ("desc", "data"):
            address = REGIONS["ETH_" + part.upper()]
            start, end = linked[".eth_" + part]
            require(start == symbols[f"__eth_{part}_start"] == address[0]
                    and end == symbols[f"__eth_{part}_end"]
                    and symbols[f"__eth_{part}_limit"] == address[1]
                    and all(x % 32 == 0 for x in (start, end, address[1])),
                    f"Ethernet {part} MPU/cache bounds differ from linker placement")
        require((symbols["__heap_start"], symbols["__heap_limit"]) == linked[".tof_heap"],
                "newlib bounds differ from reserved heap")
        require((symbols["__activation_start"], symbols["__activation_end"]) == REGIONS["ACT"],
                "activation symbols differ from reserved NPU arena")
        for name, (start, end) in REGIONS.items():
            print(f"reserve {name:8s} [0x{start:08X}, 0x{end:08X}) {end - start:,} B")
    except (KeyError, ValueError, OSError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"Live layout verification failed: {exc}\n")


if __name__ == "__main__":
    main()
