"""Exercise the firmware rep counter through its real paired-frame callback."""

import argparse
import ctypes as ct
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

import numpy as np


TARGET = Path(__file__).resolve().parent
FRAME_US = 70_000
IDLE = 255
HOLD_CLASSES = (5, 13)  # goblet_squat_hold and static_lunge_hold in the production manifest.
SHIM = """
#include "live_reps.h"
#include <stddef.h>

static live_preprocess_t frames;
static uint16_t history[LIVE_FRAMES][LIVE_PIXELS];
static live_reps_t counter;

static void on_pair(void *arg, const live_preprocess_t *state, uint64_t stamp_us)
{
    (void)arg;
    live_reps_frame(&counter, state, stamp_us);
}

void reset(void)
{
    frames = (live_preprocess_t){.history = history, .on_pair = on_pair};
    live_reps_reset(&counter);
}

void label(unsigned id, bool hold) { live_reps_label(&counter, id, hold); }
unsigned reps(unsigned id) { return live_reps_count(&counter, id); }
unsigned hold_ms(unsigned id) { return live_reps_hold_ms(&counter, id); }

static void no_window(void *arg, const live_preprocess_t *state)
{
    (void)arg;
    (void)state;
}

void push(unsigned sensor, uint64_t stamp_us, const float *depth)
{
    live_push_depth(&frames, sensor, stamp_us, depth, no_window, NULL);
}

void flush(void)
{
    live_flush_depth(&frames, no_window, NULL);
}
"""


def compile_module(folder):
    shim = folder / "rep_shim.c"
    shim.write_text(SHIM)
    binary = folder / "rep_test.so"
    subprocess.run([os.environ.get("HOST_CC", "cc"), "-Os", "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-ffp-contract=off", "-shared", "-fPIC", "-I", str(TARGET), str(shim),
                    str(TARGET / "live_preprocess.c"), str(TARGET / "live_reps.c"), "-o", str(binary), "-lm"],
                   check=True)
    lib = ct.CDLL(str(binary))
    lib.push.argtypes = (ct.c_uint, ct.c_uint64, np.ctypeslib.ndpointer(dtype=np.float32, flags="C_CONTIGUOUS"))
    lib.label.argtypes = (ct.c_uint, ct.c_bool)
    lib.reps.argtypes = lib.hold_ms.argtypes = (ct.c_uint,)
    lib.reps.restype = lib.hold_ms.restype = ct.c_uint
    lib.reset.restype = lib.label.restype = lib.push.restype = lib.flush.restype = None
    return lib


def sensor_frames(offset=0, depth=1300, background=3400, arm_depth=None):
    """Project one moving foreground rectangle into the two incoming raw frames."""
    portrait = np.full((86, 39), background, dtype=np.float32)
    if depth is not None:
        portrait[24 + offset:48 + offset, 10:30] = depth
    if arm_depth is not None:
        portrait[31:43, 8:15] = arm_depth
    sensor_a, sensor_b = np.full((2, 54, 42), background, dtype=np.float32)
    sensor_a[:, 3:] = portrait[:54]
    sensor_b[:, :-3] = portrait[32:]
    return [np.ascontiguousarray(np.rot90(sensor)) for sensor in (sensor_a, sensor_b)]


class RepTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory(prefix="vl53-reps-")
        cls.addClassCleanup(temp.cleanup)
        cls.lib = compile_module(Path(temp.name))

    def setUp(self):
        self.lib.reset()
        self.ts = FRAME_US

    def select(self, exercise):
        self.lib.label(exercise, exercise in HOLD_CLASSES)
        self.lib.label(exercise, exercise in HOLD_CLASSES)

    def feed(self, shots):
        for shot in shots:
            for sensor, frame in enumerate(sensor_frames(*shot)):
                self.lib.push(sensor, self.ts + 15_000 * sensor, frame)
            self.ts += FRAME_US
        self.lib.flush()

    def cycle(self, direction=1, use_depth=False):
        displacement = (0, 1, 2, 4, 6, 7, 7, 7, 6, 5, 4, 2, 1, 0, 0, 0)
        self.feed([(0, 1300 + direction * d * 38) if use_depth else (direction * d, 1300)
                   for d in displacement])

    def test_counts_multiple_vertical_and_depth_cycles(self):
        self.select(12)
        self.feed([(0, 1300)] * 10)
        self.cycle()
        self.cycle()
        self.assertEqual(self.lib.reps(12), 2)
        self.select(0)
        self.feed([(0, 1300)] * 8)
        self.cycle(direction=-1, use_depth=True)
        self.cycle(direction=-1, use_depth=True)
        self.assertEqual(self.lib.reps(0), 2)

    def test_counts_only_full_returns_and_ignores_opposite_lobes(self):
        self.select(12)
        self.feed([(0, 1300)] * 10 + [(7, 1650)] * 10)
        self.assertEqual(self.lib.reps(12), 0)  # At the peak.
        self.feed([(7, 1300)] * 4)  # Depth returned, posture still displaced.
        self.assertEqual(self.lib.reps(12), 0)
        self.feed([(0, 1300)] * 5)
        self.assertEqual(self.lib.reps(12), 1)
        self.cycle(direction=-1)
        self.cycle(direction=-1, use_depth=True)
        self.assertEqual(self.lib.reps(12), 1)
        self.cycle(use_depth=True)
        self.assertEqual(self.lib.reps(12), 2)

    def test_rejects_jitter_and_a_short_excursion(self):
        self.select(0)
        self.feed([(i % 3 - 1, 1300 + (i % 5 - 2) * 12) for i in range(60)])
        self.feed([(0, 1300)] * 8)
        self.feed([(7, 1300)] * 2 + [(0, 1300)] * 10)
        self.assertEqual(self.lib.reps(0), 0)

    def test_rejects_an_interrupted_cycle_and_ignores_empty_frames(self):
        self.select(12)
        self.feed([(0, 1300)] * 10 + [(7, 1300)] * 8 + [(0, None)] * 12 + [(0, 1300)] * 8)
        self.assertEqual(self.lib.reps(12), 0)
        self.cycle()
        self.assertEqual(self.lib.reps(12), 1)
        self.feed([(0, 3900)] * 12 + [(0, 150)] * 12)
        self.assertEqual(self.lib.reps(12), 1)

    def test_arm_excursion_counts_with_a_stationary_torso(self):
        self.select(0)
        self.feed([(0, 1300, 3400, 1300)] * 10)
        self.feed([(0, 1300, 3400, arm) for arm in
                   (1300, 1270, 1240, 1170, 1120, 1100, 1100, 1120, 1160, 1220, 1280, 1300, 1300)])
        self.assertEqual(self.lib.reps(0), 1)

    def test_label_flicker_cancels_partial_reps_and_confirmed_switch_resets(self):
        self.select(0)
        self.feed([(0, 1300)] * 10)
        self.cycle()
        self.feed([(0, 1300)] * 3 + [(7, 1300)] * 8)
        self.lib.label(12, False)
        self.assertEqual(self.lib.reps(12), 0)
        self.lib.label(0, False)
        self.feed([(0, 1300)] * 8)
        self.assertEqual(self.lib.reps(0), 1)
        self.select(12)
        self.assertEqual(self.lib.reps(0), 0)
        self.feed([(0, 1300)] * 8)
        self.cycle()
        self.assertEqual(self.lib.reps(12), 1)
        self.select(IDLE)
        self.cycle()
        self.assertEqual(self.lib.reps(IDLE), 0)

    def test_both_hold_classes_time_the_pose_and_reset_when_leaving_it(self):
        for exercise in HOLD_CLASSES:
            with self.subTest(exercise=exercise):
                self.lib.reset()
                self.select(exercise)
                self.feed([(0, 1300)] * 20)
                self.assertEqual(self.lib.hold_ms(exercise), 12 * FRAME_US // 1000)
                self.assertEqual(self.lib.reps(exercise), 0)
                self.feed([(7, 1300)] * 12)
                self.assertEqual(self.lib.hold_ms(exercise), 0)
                self.feed([(0, 1300)] * 20)
                self.assertGreater(self.lib.hold_ms(exercise), 0)
                self.feed([(0, None)])
                self.assertEqual(self.lib.hold_ms(exercise), 0)
                self.feed([(0, 1300)] * 20)
                self.assertGreater(self.lib.hold_ms(exercise), 0)
                self.select(12)
                self.assertEqual(self.lib.hold_ms(exercise), 0)
                self.feed([(0, 1300)] * 10)
                self.cycle()
                self.assertEqual(self.lib.reps(12), 1)


def replay_recorded(lib, raw_path, label):
    with np.load(raw_path) as take:
        frames = sorted((int(rx), sensor, int(ts), depth) for sensor, slug in enumerate(("sensor_a", "sensor_b"))
                        for rx, ts, depth in zip(take[slug + "_rx_ns"], take[slug + "_ts_us"], take[slug + "_depth"]))
    lib.reset()
    lib.label(label, label in HOLD_CLASSES)
    lib.label(label, label in HOLD_CLASSES)
    for _, sensor, timestamp, depth in frames:
        lib.push(sensor, timestamp, depth.astype(np.float32))
    lib.flush()
    return lib.reps(label)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--recorded", type=Path, help="Optionally replay a recorded frames.npz with a fixed active label.")
    parser.add_argument("--label", type=int, choices=range(16), default=0)
    args = parser.parse_args()
    result = unittest.main(argv=[parser.prog], exit=False)
    if not result.result.wasSuccessful():
        raise SystemExit(1)
    if args.recorded:
        with tempfile.TemporaryDirectory(prefix="vl53-reps-") as directory:
            lib = compile_module(Path(directory))
            count = replay_recorded(lib, args.recorded, args.label)
            print(f"{args.recorded.parent.name}: {count} detected cycles (fixed class {args.label}, no annotated count)")
