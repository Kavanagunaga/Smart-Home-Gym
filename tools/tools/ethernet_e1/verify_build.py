#!/usr/bin/env python3
"""Read-only ELF/source/backup checks. Never starts firmware or a debugger."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct


def function(source, name):
    match = re.search(r"(?:static\s+)?void\s+" + name + r"\(void\)\s*\{", source)
    assert match, name
    end = source.index("{", match.start()) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


def read_elf(path):
    data = path.read_bytes()
    header = struct.unpack_from("<16sHHIIIIIHHHHHH", data)
    assert data[:6] == b"\x7fELF\x01\x01" and header[2] == 40, "Expected little-endian ARM ELF32"
    raw = [struct.unpack_from("<IIIIIIIIII", data, header[6] + i * header[11]) for i in range(header[12])]
    names_header = raw[header[13]]
    names = data[names_header[4]:names_header[4]+names_header[5]]
    sections = {}
    symbols = {}
    for section in raw:
        name = names[section[0]:].split(b"\x00", 1)[0].decode()
        sections[name] = {"type": section[1], "address": section[3], "bytes": section[5]}
        if section[1] == 2:
            strings_header = raw[section[6]]
            strings = data[strings_header[4]:strings_header[4]+strings_header[5]]
            for pos in range(section[4], section[4]+section[5], section[9]):
                index, address, size, info, other, shndx = struct.unpack_from("<IIIBBH", data, pos)
                if shndx:
                    symbol = strings[index:].split(b"\x00", 1)[0].decode()
                    symbols[symbol] = {"address": address, "bytes": size}
    return header[4], sections, symbols


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-manifest", type=Path)
    parser.add_argument("--json-output", type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    variant = root / "platform/FSBL/eth_vis"
    original = (root / "platform/FSBL/Core/Src/main.c").read_text()
    overlay = (variant / "Core/Src/main.c").read_text()
    for name in ["SystemClock_Config", "PeriphCommonClock_Config", "MX_TIM14_Init", "MX_I3C1_Init",
                 "MX_I3C2_Init", "MX_GPIO_Init", "MX_GPDMA1_Init", "MX_DCMIPP_Init",
                 "MX_LPUART1_UART_Init", "SystemIsolation_Config"]:
        assert function(original, name) == function(overlay, name), name + " changed"
    assert "vl53l9_app();" not in overlay
    assert "eth_e1_run(eth_memory_ok);" in overlay
    baseline_count = None
    if args.baseline_manifest:
        baseline = json.loads(args.baseline_manifest.read_text())
        for name, expected in baseline.items():
            assert hashlib.sha256((root/name).read_bytes()).hexdigest() == expected["sha256"], name + " changed"
        baseline_count = len(baseline)
    elf = root / "platform/FSBL/ranging_i3c_eth_vis/vl53l9-nucleo-n657_ETH_E1.elf"
    entry, sections, symbols = read_elf(elf)
    assert sections[".isr_vector"]["address"] == 0x34180400
    for name, start, end in [(".eth_desc", 0x34300000, 0x34302000), (".eth_data", 0x34302000, 0x34320000)]:
        section = sections[name]
        assert section["type"] == 8, name + " must be NOLOAD/NOBITS"
        assert section["address"] == start and section["bytes"] > 0
        assert section["address"] + section["bytes"] <= end
        assert section["address"] % 32 == 0 and section["bytes"] % 32 == 0
    for name in ["rx_desc", "tx_desc"]:
        symbol = symbols[name]
        assert symbol["address"] % 32 == 0 and symbol["address"] >= 0x34300000
        assert symbol["address"] + symbol["bytes"] <= 0x34302000
    for name in ["rx_slots", "tx_payload", "g_eth_lwip_heap"]:
        symbol = symbols[name]
        assert symbol["address"] % 32 == 0 and symbol["address"] >= 0x34302000
        assert symbol["address"] + symbol["bytes"] <= 0x34320000
    assert symbols["_end"]["address"] == 0x34200000
    assert symbols["_Min_Heap_Size"]["address"] == 0xc8000
    assert symbols["_Min_Stack_Size"]["address"] == 0x30000
    for forbidden in ["vl53l9_app", "platform_assign_dynamic_address", "vl53l9_trigger_frame",
                      "tx_kernel_enter", "_tx_thread_schedule", "nx_ip_create", "vTaskStartScheduler"]:
        assert forbidden not in symbols, forbidden + " unexpectedly linked"
    assert "ETH1_IRQHandler" in symbols
    source = json.loads((root/".vscode/launch.json").read_text())["configurations"][0]
    workspace = json.loads((root/"ethernet-e1.code-workspace").read_text())
    launch = workspace["launch"]["configurations"][0]
    for key in source:
        if key not in {"name", "program", "imagesAndSymbols"}:
            assert launch[key] == source[key], "Unexpected debug change: " + key
    assert launch["serverExtLoader"] == [] and launch["preBuild"] == "" and "preLaunchTask" not in launch
    for part in ["HAL", "LAN8742", "lwIP"]:
        prefix = {"HAL": "Drivers/STM32N6xx_HAL_Driver", "LAN8742": "Drivers/lan8742", "lwIP": "Middlewares/lwip"}[part]
        dependencies = json.loads((variant/"DEPENDENCIES.json").read_text())
        for name, expected in dependencies[part]["files"].items():
            assert hashlib.sha256((variant/prefix/name).read_bytes()).hexdigest() == expected, "Vendor source modified: " + name
    report = {"baseline_files_verified_unchanged": baseline_count, "clock_GPIO_I3C_TIM14_functions_identical": True,
              "ELF": str(elf), "ELF_sha256": hashlib.sha256(elf.read_bytes()).hexdigest(),
              "entry": hex(entry), "sections": {name: sections[name] for name in [".isr_vector", ".text", ".data", ".bss", ".eth_desc", ".eth_data"]},
              "DMA_symbols": {name: symbols[name] for name in ["rx_desc", "tx_desc", "rx_slots", "tx_payload", "g_eth_lwip_heap"]},
              "boot_debug_baseline_preserved": True, "no_ToF_or_RTOS_runtime_linked": True,
              "vendor_hashes_verified": True, "hardware_executed": False}
    if args.json_output:
        args.json_output.write_text(json.dumps(report, indent=2) + "\n")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
