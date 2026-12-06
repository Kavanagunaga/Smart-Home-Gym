"""Cross-check the linked ELF, GNU ld map, and Neural-ART memory report."""

import argparse
from itertools import pairwise
from pathlib import Path
import re
import struct
import subprocess


REGIONS = {
    "SHADOW": (0x34064000, 0x340B8000),
    "WEIGHTS": (0x340B8000, 0x340D0000),
    "STACK": (0x340D0000, 0x34100000),
    "IMAGE": (0x34180400, 0x34200000),
    "ACT": (0x34200000, 0x343C0000),
}
SPECIAL = {".golden_shadow": "SHADOW", ".npu_weights": "WEIGHTS", ".stack": "STACK"}
REQUIRED = {".isr_vector", ".text", ".rodata", ".data", ".bss", ".npu_weight_initializer"}
SIZES = {".golden_shadow": 321984}
SYMBOLS = ("NPU0_IRQHandler", "golden_input_breakpoint", "golden_result_breakpoint",
           "stai_network_run", "mcu_cache_clean_range")
SECTION = re.compile(r"^\s+\d+\s+(\.\S+)\s+(\w+)\s+(\w+)\s+(\w+)\s+(\w+)\s+2\*\*\d+\n([^\n]+)", re.M)
USED_POOL = re.compile(r"^\s*(\w+)\s+\[0x[0-9A-Fa-f]+\s*-\s*0x[0-9A-Fa-f]+\]:\s+(0x[0-9A-Fa-f]+)-(0x[0-9A-Fa-f]+)\s*$", re.M)


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify_startup(elf_bytes, linked, contents, executable, symbols, link_map):
    for name in (".init", ".fini"):
        require(name in executable, f"missing separate executable {name} output section")
        start, end = linked[name]
        parts = re.findall(rf"^ +{re.escape(name)} +([0-9a-fx]+) +([0-9a-fx]+) +"
                           r"[^\n]*/(crti|crtn)\.o\s*$", link_map, re.M)
        require([part[2] for part in parts] == ["crti", "crtn"], f"missing CRT fragments for {name}")
        (first, first_size, _), (last, last_size, _) = parts
        require(int(first, 16) == start and int(last, 16) == start + int(first_size, 16)
                and int(last, 16) + int(last_size, 16) == end
                and symbols["_" + name[1:]] == start, f"interleaved CRT fragments in {name}")

    def startup_words(name):
        require(name in contents, f"{name} has no file contents")
        start, end = linked[name]
        return struct.iter_unpack("<I", elf_bytes[contents[name]:contents[name] + end - start])

    vector = startup_words(".isr_vector")
    sp, = next(vector)
    reset, = next(vector)
    require(sp == symbols["_estack"] == REGIONS["STACK"][1]
            and symbols["_sstack"] == REGIONS["STACK"][0], "incorrect reset stack bounds")
    require(reset == (symbols["Reset_Handler"] | 1), "incorrect Thumb reset vector")
    require(linked[".data"] == (symbols["_sdata"], symbols["_edata"])
            and symbols["_sidata"] == symbols["_sdata"] and ".data" in contents,
            "incorrect initialized data bounds or load address")
    require(linked[".bss"] == (symbols["_sbss"], symbols["_ebss"]) and ".bss" not in contents,
            "incorrect BSS bounds or load contents")
    require(all(symbols[name] % 4 == 0 for name in ("_sidata", "_sdata", "_edata", "_sbss", "_ebss")),
            "startup data/BSS loops require word alignment")

    text = linked[".text"]
    for name in (".preinit_array", ".init_array", ".fini_array"):
        begin = symbols.get("__" + name[1:] + "_start")
        end = symbols.get("__" + name[1:] + "_end")
        if name != ".fini_array":
            require(begin is not None and end is not None and begin <= end,
                    f"missing or reversed constructor bounds for {name}")
            require(linked.get(name, (begin, begin)) == (begin, end), f"incorrect bounds for {name}")
        if name in linked:
            for (pointer,) in startup_words(name):
                require(pointer & 1 and text[0] <= pointer - 1 < text[1],
                        f"{name} contains invalid Thumb pointer 0x{pointer:08X}")
    print("Startup OK. CRT fragments are contiguous and constructor pointers resolve to loaded Thumb code.")


def verify(elf, map_file, report, objdump, nm, *, regions=REGIONS, special=SPECIAL,
           sizes=SIZES, strong_symbols=SYMBOLS):
    link_map = map_file.read_text()
    for name, (start, end) in regions.items():
        row = re.search(rf"^{name}\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+", link_map, re.M)
        require(row and tuple(int(value, 16) for value in row.groups()) == (start, end - start),
                f"unexpected linker region {name}")

    for left, right in pairwise(sorted(regions.values())):
        require(left[1] <= right[0], "linker regions overlap")
    sections = subprocess.check_output([objdump, "-h", elf], text=True)
    linked, contents, executable = {}, {}, set()
    for name, size, vma, lma, offset, flags in SECTION.findall(sections):
        length, start, load = (int(value, 16) for value in (size, vma, lma))
        if "ALLOC" not in flags or not length:
            continue
        bank = special.get(name, "IMAGE")
        lower, upper = regions[bank]
        require(lower <= start < start + length <= upper, f"{name} spills outside {bank}")
        require(("LOAD" not in flags if name in special else load == start),
                f"unexpected debugger load address or load flags for {name}")
        map_row = re.search(rf"^{re.escape(name)}\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)", link_map, re.M)
        require(map_row and tuple(int(value, 16) for value in map_row.groups()) == (start, length),
                f"ELF and map differ for {name}")
        linked[name] = start, start + length
        if "CONTENTS" in flags and "LOAD" in flags:
            contents[name] = int(offset, 16)
        if "CODE" in flags and name in contents:
            executable.add(name)
    required = REQUIRED | special.keys()
    require(required <= linked.keys(), f"ELF is missing required sections {required - linked.keys()}")
    for left, right in pairwise(sorted(linked.values())):
        require(left[1] <= right[0], "linked ELF sections overlap")
    require(linked[".stack"] == regions["STACK"], "stack bounds differ from MSPLIM/SP")
    for name, size in sizes.items():
        start, end = linked[name]
        require(start == regions[special[name]][0] and end - start == size,
                f"unexpected {name} address or size")
    require(linked[".isr_vector"][0] == regions["IMAGE"][0], "unexpected vector table address")

    report_text = report.read_text()
    for name in ("octoFlash", "hyperRAM"):
        require(re.search(rf"^\s*{name}\s+\[[^\n]+\]:\s+0\s+B\s*/", report_text, re.M),
                f"{name} has allocations or is missing from the compiler report")
    used = {name: (int(start, 16), int(end, 16)) for name, start, end in USED_POOL.findall(report_text)}
    require(set(used) == {"sramWeights", "npuRAM3", "npuRAM4", "npuRAM5", "npuRAM6"},
            f"unexpected compiler allocations {list(used)}")
    for left, right in pairwise(sorted(used.values())):
        require(left[1] <= right[0], "compiler pools overlap")
    for i in range(4):
        lower = regions["ACT"][0] + i * 0x70000
        start, end = used[f"npuRAM{i + 3}"]
        require(start == lower and start < end <= lower + 0x70000, "activation outside its compiler bank")

    weights_start, weights_end = used["sramWeights"]
    require((weights_start, weights_end) == linked[".npu_weights"],
            "compiler weights and runtime weight reservation differ")
    init_start, init_end = linked[".npu_weight_initializer"]
    require(init_end - init_start == weights_end - weights_start, "weight initializer size differs")
    symbol_table = subprocess.check_output([nm, "--defined-only", elf], text=True)
    for symbol in strong_symbols:
        require(re.search(rf"^[0-9a-f]+ T {symbol}$", symbol_table, re.M), f"{symbol} is missing or weak")
    symbols = {name: int(address, 16)
               for address, name in re.findall(r"^([0-9a-f]+) \w (\S+)$", symbol_table, re.M)}
    verify_startup(elf.read_bytes(), linked, contents, executable, symbols, link_map)

    image = [bounds for name, bounds in linked.items() if name not in special]
    image_start, image_end = min(start for start, _ in image), max(end for _, end in image)
    print("ELF/map/compiler layout OK. All firmware load sections are in AXISRAM2.")
    print(f"IMAGE       [0x{image_start:08X}, 0x{image_end:08X}) {image_end - image_start:,} B incl. gaps")
    for name, (start, end) in sorted({**used, **{kind: linked[section] for section, kind in special.items()
                                                if kind != "WEIGHTS"}}.items(), key=lambda item: item[1]):
        print(f"{name:11s} [0x{start:08X}, 0x{end:08X}) {end - start:,} B")
    return linked, symbols


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("elf", "map", "report"):
        parser.add_argument(f"--{option}", type=Path, required=True)
    for option in ("objdump", "nm"):
        parser.add_argument(f"--{option}", required=True)
    args = parser.parse_args()
    try:
        verify(args.elf, args.map, args.report, args.objdump, args.nm)
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        parser.exit(1, f"Layout verification failed: {exc}\n")
