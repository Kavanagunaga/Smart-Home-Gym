#!/usr/bin/env python3
"""Host tests of the production platform C; no MCU/driver execution or downloads."""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("names", nargs="*")
    parser.add_argument("--no-sanitize", action="store_true")
    parser.add_argument("--source", type=Path)
    parser.add_argument("--baseline-cache-stubs", action="store_true")
    args = parser.parse_args()
    here = Path(__file__).resolve().parent
    root = here.parents[1]
    names = args.names or [
        "lifetime", "overlap", "sync_overlap", "reentry", "dma_busy",
        "abort_pending", "dma_enabled", "request_active", "reuse",
        "error_pending", "i3c_abort_pending", "partial_start", "early_failures",
        "sync_failures", "isolation", "invalid", "primask",
        "cache_prepare", "cache_bounds", "cache_finish", "cache_abort", "cache_error", "cache_model",
        "cache_dma_error", "cache_partial", "cache_unprepared",
        "cache_cancel",
    ]
    with tempfile.TemporaryDirectory(prefix="vl53l9-async-tests-") as temporary:
        binary = Path(temporary) / "test_async_lifetime"
        command = [
            os.environ.get("CC", "gcc"), "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
            "-fno-omit-frame-pointer", "-fno-optimize-sibling-calls",
            "-I" + str(here), "-I" + str(root / "app"), "-I" + str(root / "drivers/vl53l9"),
            "-x", "c", str(args.source or root / "interface/vl53l9/vl53l9_platform.c"),
            str(here / "test_async_lifetime.c"), "-o", str(binary),
        ]
        if not args.no_sanitize:
            command += ["-fsanitize=address,undefined", "-fsanitize-address-use-after-scope",
                        "-fno-sanitize-recover=all"]
        if args.baseline_cache_stubs:
            command += ["-DCACHE_API_STUBS_FOR_BASELINE"]
        subprocess.run(command, check=True)
        environment = os.environ.copy()
        environment["ASAN_OPTIONS"] = "detect_stack_use_after_return=1:halt_on_error=1:detect_leaks=0"
        failures = 0
        for name in names:
            try:
                result = subprocess.run([str(binary), name], env=environment, capture_output=True, text=True,
                                        timeout=5)
            except subprocess.TimeoutExpired:
                failures += 1
                print("FAIL " + name + " (5 s timeout)", flush=True)
                continue
            print(("PASS " if result.returncode == 0 else "FAIL ") + name, flush=True)
            if result.returncode:
                failures += 1
                print(result.stderr, flush=True)
        print(f"{len(names) - failures}/{len(names)} passed", flush=True)
        return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
