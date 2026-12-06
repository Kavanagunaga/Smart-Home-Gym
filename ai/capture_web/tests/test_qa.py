import csv
import json
from pathlib import Path
import re
import shutil
import subprocess
from tempfile import TemporaryDirectory
import time
import unittest

import numpy as np
from pydantic import ValidationError

from server import APP_DIR, Capture, Dataset, FIELDS, GEOMETRY, Labels, SENSORS, SHAPE, Take
from server import pair_timestamp_skews, summarize_qa


def recording(a, b):
    data = {}
    for name, timestamps in (("sensor_a", a), ("sensor_b", b)):
        data[f"{name}_ts_us"] = np.asarray(timestamps, dtype=np.uint64)
        data[f"{name}_depth"] = np.full((len(timestamps), 2, 2), 500, dtype=np.uint16)
    return data


class PairingTests(unittest.TestCase):
    def test_nearest_pairs_sort_and_include_exact_limit(self):
        self.assertEqual(pair_timestamp_skews([210_000, 0, 90_000], [260_000, 100_000, 20_000]),
                         [10_000, 20_000, 50_000])

    def test_lost_frame_does_not_steal_exact_match_at_twenty_fps(self):
        self.assertEqual(pair_timestamp_skews([100_000, 150_000, 200_000], [150_000, 200_000]), [0, 0])
        self.assertEqual(pair_timestamp_skews([150_000, 200_000], [100_000, 150_000, 200_000]), [0, 0])

    def test_pair_removal_exposes_next_closest_available_frames(self):
        self.assertEqual(pair_timestamp_skews([0, 40_000], [41_000, 50_000]), [1000, 50_000])

    def test_does_not_reuse_frames_or_consume_out_of_window_future_frame(self):
        self.assertEqual(pair_timestamp_skews([0, 200_000, 200_001], [200_000]), [0])
        self.assertEqual(pair_timestamp_skews([], [1]), [])
        self.assertEqual(pair_timestamp_skews([1], []), [])

    def test_duplicate_timestamps_use_distinct_frames_and_math_does_not_wrap(self):
        first = 2**64 - 10_000
        self.assertEqual(pair_timestamp_skews([first + 5, first + 5], [first, first]), [5, 5])
        self.assertEqual(pair_timestamp_skews([2**64 - 1], [1]), [])


class QATests(unittest.TestCase):
    def test_summary_rates_valid_pixels_and_pair_skew(self):
        data = recording([0, 100_000, 200_000], [12_000, 88_000, 224_000])
        data["sensor_a_depth"][0] = [[0, 12000], [11999, 12001]]
        summary = summarize_qa(data, 0.25, {}, {}, False)
        self.assertEqual(summary["status"], "pass")
        self.assertEqual(summary["paired_frames"], 3)
        self.assertEqual(summary["median_skew_ms"], 12)
        self.assertEqual(summary["max_skew_ms"], 24)
        self.assertEqual(summary["sensors"]["sensor_a"]["effective_fps"], 12)
        self.assertEqual(summary["sensors"]["sensor_a"]["valid_pixel_pct"], 75)
        self.assertEqual(summary["sensors"]["sensor_b"]["valid_pixel_pct"], 100)

    def test_warns_for_out_of_window_frames_and_reports_only_accepted_pair_skew(self):
        summary = summarize_qa(recording([0, 100_000], [0, 151_000]), 0.2, {}, {}, False)
        self.assertEqual(summary["paired_frames"], 1)
        self.assertEqual(summary["median_skew_ms"], 0)
        self.assertEqual(summary["max_skew_ms"], 0)
        self.assertEqual(summary["out_of_window_frames"], 2)
        self.assertEqual(summary["max_nearest_skew_ms"], 51)
        self.assertEqual(summary["status"], "warn")
        self.assertIn("skew_over_limit", summary["warnings"])

    def test_warns_for_transport_crc_and_write_errors(self):
        drops = {"sensor_a": {"missing": 1}, "sensor_b": {"frame_crc_errors": 2}}
        summary = summarize_qa(recording([0], [0]), 0.1, drops, {"fragment_crc_errors": 1}, True)
        self.assertEqual(set(summary["warnings"]), {"udp_drop", "crc_error", "capture_write_error"})
        self.assertEqual(summary["fragment_crc_errors"], 1)
        self.assertEqual(summary["status"], "warn")

    def test_no_sensor_frames_use_null_skew_and_valid_pixel_percentage(self):
        summary = summarize_qa(recording([], [0]), 0.0, {}, {}, False)
        self.assertEqual(summary["paired_frames"], 0)
        self.assertIsNone(summary["median_skew_ms"])
        self.assertIsNone(summary["max_nearest_skew_ms"])
        self.assertIsNone(summary["sensors"]["sensor_a"]["valid_pixel_pct"])
        self.assertEqual(summary["sensors"]["sensor_b"]["effective_fps"], 0)
        self.assertIn("missing_sensor", summary["warnings"])


class CaptureTests(unittest.TestCase):
    def test_packet_crc_deltas_ignore_start_baseline_and_in_flight_frames(self):
        with TemporaryDirectory() as tmp:
            capture = Capture(Dataset(Path(tmp)), mock=False)
            report = {
                "session": "abcd", "fragment_crc_errors": 5, "status_crc_errors": 8,
                "sensors": [dict(sensor=0, missing=1, pending=1, expired=0, evicted=0,
                                 conflicts=0, frame_crc_errors=0)],
            }
            capture.report(report)
            pixels = np.full(SHAPE, 500, dtype="<u2")
            capture.frame(0, pixels, 0, 1, time.monotonic_ns())
            capture.start(Labels(exercise="squat"))
            for sensor in range(2):
                capture.frame(sensor, pixels, 50_000, 2, time.monotonic_ns())
            capture.report(dict(report, fragment_crc_errors=6, status_crc_errors=9))
            periodic_report = dict(report, fragment_crc_errors=6)
            del periodic_report["status_crc_errors"]
            capture.report(periodic_report)
            summary = capture.stop()["qa_summary"]
            self.assertEqual(summary["warnings"], ["crc_error"])
            self.assertEqual(summary["fragment_crc_errors"], 1)
            self.assertEqual(summary["status_crc_errors"], 1)


class DatasetTests(unittest.TestCase):
    def test_take_persists_each_blend_mode_and_rejects_unknown_mode(self):
        with self.assertRaises(ValidationError):
            Labels(exercise="squat", stitch_blend_mode="linear")
        for mode in ("seam_cut", "depth_gated_blend"):
            with self.subTest(mode=mode), TemporaryDirectory() as tmp:
                dataset = Dataset(Path(tmp))
                labels = Labels(exercise="squat", stitch_blend_mode=mode)
                take = Take(dataset, labels, "mock", [{}, {}])
                take.finish([{}, {}])
                stored = dataset.destination(take.save(dataset)["id"]) / "metadata.json"
                self.assertEqual(json.loads(stored.read_text())["geometry"]["stitch_blend_mode"], mode)

    def test_take_saves_selected_geometry_and_validates_bounds(self):
        for values in ({"overlap_rows_px": 41}, {"overlap_rows_px": -1},
                       {"sensor_b_dx_px": 11}, {"sensor_b_dx_px": -11}, {"overlap_rows_px": 2.5}):
            with self.subTest(values=values), self.assertRaises(ValidationError):
                Labels(exercise="squat", **values)
        with TemporaryDirectory() as tmp:
            dataset = Dataset(Path(tmp))
            labels = Labels(exercise="squat", overlap_rows_px=0, sensor_b_dx_px=-10)
            take = Take(dataset, labels, "mock", [{}, {}])
            take.finish([{}, {}])
            target = dataset.destination(take.save(dataset)["id"])
            geometry = json.loads((target / "metadata.json").read_text())["geometry"]
            self.assertEqual(geometry, {**GEOMETRY, "overlap_rows_px": 0, "sensor_b_dx_px": -10})

    def test_new_take_preserves_npz_and_manifest_schema_and_reads_legacy_take(self):
        with TemporaryDirectory() as tmp:
            dataset = Dataset(Path(tmp))
            old_id = "earlier/squat/20261125_010101_earlier_squat"
            old_path = dataset.destination(old_id)
            old_path.mkdir(parents=True)
            original = '{"exercise":"squat","notes":"an older take"}'
            (old_path / "metadata.json").write_text(original)
            with dataset.manifest.open("w", newline="") as handle:
                writer = csv.DictWriter(handle, fieldnames=FIELDS)
                writer.writeheader()
                writer.writerow({"id": old_id, "exercise": "squat", "person": "earlier"})

            zero_drops = [{}, {}]
            take = Take(dataset, Labels(exercise="squat"), "mock", zero_drops)
            for sensor in range(2):
                pixels = np.full(SHAPE, 550 + sensor, dtype="<u2")
                take.offer(sensor, pixels.tobytes(), 1000 + sensor, 1, 1500 + sensor)
            take.finish(zero_drops)
            saved = take.save(dataset)

            target = dataset.destination(saved["id"])
            metadata = json.loads((target / "metadata.json").read_text())
            self.assertEqual(metadata["geometry"], GEOMETRY)
            self.assertEqual(metadata["geometry"]["stitch_top_sensor"], "sensor_a")
            self.assertEqual(metadata["geometry"]["sensor_b_dx_px"], 3)
            self.assertEqual(metadata["geometry"]["overlap_rows_px"], 28)
            self.assertEqual(metadata["geometry"]["stitch_blend_mode"], "seam_cut")
            self.assertEqual(metadata["qa_summary"], saved["qa_summary"])
            self.assertEqual(saved["qa_summary"]["paired_frames"], 1)
            with np.load(target / "frames.npz", allow_pickle=False) as frames:
                fields = {"depth": "uint16", "ts_us": "uint64", "frame_id": "uint32", "rx_ns": "uint64"}
                self.assertEqual(set(frames.files), {f"{name}_{key}" for name in SENSORS for key in fields})
                for name in SENSORS:
                    for field, dtype in fields.items():
                        self.assertEqual(frames[f"{name}_{field}"].dtype, np.dtype(dtype))
                    self.assertEqual(frames[f"{name}_depth"].shape, (1, *SHAPE))
            current, legacy = dataset.recent()
            self.assertEqual(current["qa_summary"], saved["qa_summary"])
            self.assertIsNone(legacy.get("qa_summary"))
            self.assertEqual((old_path / "metadata.json").read_text(), original)
            self.assertEqual(dataset.manifest.read_text().splitlines()[0], ",".join(FIELDS))


class PreviewTests(unittest.TestCase):
    @unittest.skipUnless(shutil.which("node"), "Node is required to run the JavaScript pixel unit test")
    def test_preview_composition_avoids_hand_wall_average(self):
        html = (APP_DIR / "static" / "index.html").read_text()
        functions = []
        for name in ("isValidDepth", "composeStitchPixel"):
            match = re.search(rf"^  function {name}\(.*?^  }}", html, re.MULTILINE | re.DOTALL)
            self.assertIsNotNone(match, name)
            functions.append(match[0])
        gate = re.search(r"^  const DEPTH_BLEND_GATE_MM = .*;$", html, re.MULTILINE)
        self.assertIsNotNone(gate)
        script = "\n".join([
            "const INVALID = 12000;",
            gate[0],
            "const { strictEqual } = require('assert');",
            *functions,
            """strictEqual(composeStitchPixel(1100, 3500, 9, 21, 'seam_cut'), 1100);
            strictEqual(composeStitchPixel(1100, 3500, 10, 21, 'seam_cut'), 3500);
            strictEqual(composeStitchPixel(1100, 3500, 10, 21, 'depth_gated_blend'), 1100);
            strictEqual(composeStitchPixel(3500, 1100, 10, 21, 'depth_gated_blend'), 1100);
            strictEqual(composeStitchPixel(1100, 1350, 10, 21, 'depth_gated_blend'), 1225);
            strictEqual(composeStitchPixel(1100, 1351, 10, 21, 'depth_gated_blend'), 1100);
            for (const mode of ['seam_cut', 'depth_gated_blend']) {
              strictEqual(composeStitchPixel(0, 1100, 9, 21, mode), 1100);
              strictEqual(composeStitchPixel(1100, 65535, 10, 21, mode), 1100);
              strictEqual(composeStitchPixel(0, 12000, 10, 21, mode), 12000);
            }""",
        ])
        result = subprocess.run(["node"], input=script, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == "__main__":
    unittest.main()
