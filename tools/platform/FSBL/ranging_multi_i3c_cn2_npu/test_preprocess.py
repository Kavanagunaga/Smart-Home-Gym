"""Compile the firmware preprocessing for x86 and replay the golden take."""

import ctypes as ct
import os
import re
from pathlib import Path
import subprocess
import tempfile
import sys

import numpy as np


TARGET = Path(__file__).resolve().parent
AI = Path(os.environ.get("AI_ROOT") or TARGET.parents[5] / "ai").expanduser()
RUN = AI / "reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203"
GOLDEN = Path(sys.argv[1]) if len(sys.argv) > 1 else RUN / "int8_dryrun/golden_vector"
FIXTURE = r"""
#include "live_preprocess.h"
#include <string.h>

static uint16_t history[LIVE_FRAMES][LIVE_PIXELS];
static live_preprocess_t state = {.history = history};
static int8_t encoded[LIVE_INPUT_BYTES];
static uint32_t wanted;
static unsigned found;

static void window(void *arg, const live_preprocess_t *s)
{
    (void)arg;
    if (wanted == s->paired - LIVE_FRAMES) {
        live_encode_window(s, encoded);
        ++found;
    }
}

void reset(unsigned start)
{
    state = (live_preprocess_t){.history = history};
    wanted = start;
    found = 0;
}

void push(unsigned sensor, uint64_t timestamp, const float *frame)
{
    live_push_depth(&state, sensor, timestamp, frame, window, 0);
}

const int8_t *finish(void)
{
    live_flush_depth(&state, window, 0);
    return found == 1 && state.queue_drops == 0 ? encoded : 0;
}
"""


def main():
    header = (GOLDEN / "golden_expected.h").read_text()
    take, start = re.search(r"Validation take (.*), paired frame start (\d+)", header).groups()
    raw_root = Path(os.environ.get("RAW_SESSIONS_ROOT") or AI / "datasets/raw_sessions").expanduser()
    session = raw_root / take / "frames.npz"
    if not session.is_file():
        raise SystemExit(f"Original parity take is required at {session}. "
                         "For the shipped ONNX check, run capture_web.verify_golden from ai/.")
    with np.load(session) as capture:
        # Exercise the actual receiver-side order for the 100 ms pairing rule.
        frames = sorted((int(rx), sensor, int(ts), depth) for sensor, slug in enumerate(("sensor_a", "sensor_b"))
                        for rx, ts, depth in zip(capture[slug + "_rx_ns"], capture[slug + "_ts_us"],
                                                capture[slug + "_depth"]))

    with tempfile.TemporaryDirectory(prefix="vl53-live-parity-") as tmp:
        shim = Path(tmp) / "shim.c"
        shim.write_text(FIXTURE)
        lib = shim.with_suffix(".so")
        subprocess.run([os.environ.get("HOST_CC", "cc"), "-O3", "-std=c11", "-Wall", "-Wextra", "-Werror", "-ffp-contract=off",
                        "-fPIC", "-shared", "-I", str(TARGET), str(TARGET / "live_preprocess.c"),
                        str(shim), "-o", str(lib), "-lm"], check=True)
        c = ct.CDLL(str(lib))
        c.reset.argtypes = (ct.c_uint,)
        c.push.argtypes = (ct.c_uint, ct.c_uint64, np.ctypeslib.ndpointer(dtype=np.float32, flags="C_CONTIGUOUS"))
        c.finish.restype = ct.POINTER(ct.c_int8)
        c.reset(int(start))
        for _, sensor, ts, depth in frames:
            c.push(sensor, ts, depth.astype(np.float32))
        result = c.finish()
        if not result:
            raise SystemExit("C replay did not emit the golden window or a pending queue overflowed")
        expected = np.fromfile(GOLDEN / "golden_input_s8.bin", dtype=np.int8)
        actual = np.ctypeslib.as_array(result, shape=(321984,))
        if len(expected) != len(actual):
            raise SystemExit("Unexpected golden input size")
        error = np.abs(actual.astype(np.int16) - expected.astype(np.int16))
        print(f"{take} paired frame {start}: max diff {error.max()} LSB, "
              f"{np.count_nonzero(error == 0):,}/{len(expected):,} bytes exact")
        if error.max() > 1:
            raise SystemExit("C/Python preprocessing exceeds the 1-LSB tolerance")


if __name__ == "__main__":
    main()
