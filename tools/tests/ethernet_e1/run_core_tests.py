#!/usr/bin/env python3
"""Memory-only native tests of identity and the target's actual pinned lwIP core."""
from pathlib import Path
import os
import subprocess
import tempfile


def main():
    here = Path(__file__).resolve().parent
    root = here.parents[1]
    variant = root / "platform/FSBL/eth_vis"
    environment = os.environ.copy()
    environment["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1"
    with tempfile.TemporaryDirectory(prefix="eth-e1-core-tests-") as temporary:
        common = ["gcc", "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                  "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I" + str(variant / "Inc")]
        identity = Path(temporary) / "identity"
        subprocess.run(common + [str(here / "test_identity.c"), str(variant / "Src/eth_e1_identity.c"),
                                 "-o", str(identity)], check=True)
        subprocess.run([str(identity)], check=True, env=environment)
        print("PASS UID-derived locally administered unicast MAC, determinism and invalid UID handling", flush=True)
        sources = sorted((variant / "Middlewares/lwip/src/core").glob("*.c"))
        sources += sorted((variant / "Middlewares/lwip/src/core/ipv4").glob("*.c"))
        sources += [variant / "Middlewares/lwip/src/netif/ethernet.c"]
        wire = Path(temporary) / "wire"
        subprocess.run(common + ["-I" + str(variant / "Middlewares/lwip/src/include"),
                                 str(here / "test_lwip_wire.c"), *map(str, sources), "-o", str(wire)], check=True)
        subprocess.run([str(wire)], check=True, env=environment)


if __name__ == "__main__":
    main()
