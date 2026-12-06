#!/usr/bin/env python3
"""Exercise the production E1 TX function with a host fake DMA/HAL boundary."""
from pathlib import Path
import re
import resource
import os
import subprocess
import tempfile


def extract(source, declaration):
    match = re.search(declaration + r"\s*\{", source, re.M)
    assert match, declaration
    end = source.index("{", match.start()) + 1
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


def main():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    here = Path(__file__).resolve().parent
    root = here.parents[1]
    source = (root / "platform/FSBL/eth_vis/Src/ethernetif_e1.c").read_text()
    fixture = (here / "tx_fixture.c.in").read_text()
    for marker, declaration in [
        ("FREE_CALLBACK", r"^void HAL_ETH_TxFreeCallback\(uint32_t \*buffer\)"),
        ("FAILED_QUERY", r"^bool ethernetif_e1_failed\(void\)"),
        ("LINKOUTPUT", r"^static err_t e1_linkoutput\(struct netif \*netif, struct pbuf \*p\)"),
    ]:
        fixture = fixture.replace("/* " + marker + " */", extract(source, declaration))
    names = ["success", "submit_partial", "timeout_wrap", "mac_error", "missing_release", "oversized", "fatal_pending", "fatal_during_tx"]
    failures = 0
    with tempfile.TemporaryDirectory(prefix="eth-e1-tx-tests-") as temporary:
        c = Path(temporary) / "tx.c"
        binary = c.with_suffix("")
        c.write_text(fixture)
        subprocess.run(["gcc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-g", "-O1",
                        "-fsanitize=address,undefined", "-fno-sanitize-recover=all", str(c), "-o", str(binary)], check=True)
        for name in names:
            environment = os.environ.copy()
            # No heap allocations in this fixture; LSan cannot run under the sandbox tracer.
            environment["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1"
            result = subprocess.run([str(binary), name], capture_output=True, text=True, timeout=3, env=environment)
            print(("PASS " if result.returncode == 0 else "FAIL ") + name)
            if result.returncode:
                failures += 1
                print(result.stdout + result.stderr)
    print(f"{len(names)-failures}/{len(names)} passed")
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
