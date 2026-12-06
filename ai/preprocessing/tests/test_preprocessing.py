import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

import numpy as np

from preprocessing.align import pair_timestamps, portrait
from preprocessing.build_windows import build_dataset
from preprocessing.preprocess import (
    DepthConfig, background_reference, dual_tensor, export_session, foreground_overlap_iou,
    nearest_background, preprocess_depth, render_session, session_backgrounds, stitched_depth,
)
from preprocessing.validate_sessions import load_session, scan_sessions


def make_session(root, person, exercise, session_id, started_at, count=5, changes=None):
    path = root / person / exercise / session_id
    path.mkdir(parents=True)
    depth = np.broadcast_to(np.arange(2268, dtype=np.uint16).reshape(42, 54) + 300,
                            (count, 42, 54)).copy()
    times = np.arange(count, dtype=np.uint64) * 96_000 + 80_000
    fields = {}
    for sensor in ("sensor_a", "sensor_b"):
        fields.update({f"{sensor}_depth": depth, f"{sensor}_ts_us": times + (sensor == "sensor_a") * 4000,
                       f"{sensor}_frame_id": np.arange(count, dtype=np.uint32)[::-1],
                       f"{sensor}_rx_ns": times * 1000})
    np.savez(path / "frames.npz", **fields)
    metadata = dict(person=person, exercise=exercise, started_at=started_at, duration_s=1.0,
                    depth_shape=[42, 54], invalid_depth_mm=12000, capture_write_error=False,
                    udp_drop_stats={sensor: dict(missing=0, queue_dropped=0, sensor_missing=0,
                                                frame_crc_errors=0)
                                    for sensor in ("sensor_a", "sensor_b")})
    metadata.update(changes or {})
    (path / "metadata.json").write_text(json.dumps(metadata))
    return path


class AlignmentTests(unittest.TestCase):
    def test_every_pixel_matches_capture_web_sampler(self):
        raw = np.arange(42 * 54).reshape(1, 42, 54)
        y, x = np.indices((54, 42))
        np.testing.assert_array_equal(portrait(raw)[0], raw.ravel()[(41 - x) * 54 + y])
        self.assertEqual(portrait(raw)[0, 53, 0], raw[0, 41, 53])

    def test_timestamp_matching_uses_original_indices_and_prefers_exact_match(self):
        matches = pair_timestamps([200_000, 100_000, 150_000], [200_000, 150_000])
        np.testing.assert_array_equal(matches.a_indices, [2, 0])
        np.testing.assert_array_equal(matches.b_indices, [1, 0])
        np.testing.assert_array_equal(matches.skew_us, [0, 0])

    def test_inclusive_boundary_and_unsigned_safety(self):
        matches = pair_timestamps(np.array([0, 300_000, 2**64 - 1], dtype="uint64"),
                                  np.array([50_000, 350_001], dtype="uint64"))
        np.testing.assert_array_equal(matches.skew_us, [50_000])
        self.assertEqual(len(np.unique(matches.b_indices)), len(matches.b_indices))
        self.assertEqual(len(pair_timestamps([], [0]).a_indices), 0)


class TensorTests(unittest.TestCase):
    def test_depth_and_mask_channel_order_and_invalid_setting(self):
        raw = np.array([[[0, 299, 1650, 3100, 12000, 65535]]], dtype=np.uint16)
        depth, mask = preprocess_depth(raw, DepthConfig(invalid_fill=1))
        np.testing.assert_array_equal(depth, [[[1, 0, .5, 1, 1, 1]]])
        np.testing.assert_array_equal(mask, [[[0, 1, 1, 1, 0, 0]]])
        b = np.full(raw.shape, 3000, dtype=np.uint16)
        stacked = dual_tensor(raw, b, DepthConfig(invalid_fill=1))
        np.testing.assert_array_equal(stacked[:, 0], depth)
        np.testing.assert_array_equal(stacked[:, 1], mask)
        np.testing.assert_array_equal(stacked[:, 2:], 1)
        self.assertEqual(dual_tensor(raw, b, DepthConfig(include_masks=False)).shape, (1, 2, 1, 6))

    def test_subtract_background_median_ignores_invalid_and_keeps_nearer_points(self):
        background = background_reference(np.array([[[1000, 0, 12000]],
                                                    [[1200, 0, 12000]],
                                                    [[0, 0, 12000]]], dtype=np.uint16))
        np.testing.assert_equal(background, [[1100, np.nan, np.nan]])
        current = np.array([[[1050, 1000, 0]], [[1000, 1000, 300]]], dtype=np.uint16)
        _, mask = preprocess_depth(current, DepthConfig(), background)
        np.testing.assert_array_equal(mask, [[[0, 1, 0]], [[1, 1, 1]]])

    def test_stitch_shift_overlap_ramp_and_invalid_fallback(self):
        a = np.full((1, 54, 42), 2200, dtype=np.uint16)
        b = np.full_like(a, 2000)
        a[0, 0, 3] = 700
        b[0, 53, 0] = 900
        b[0, 3, 1] = 12000
        a[0, 45, 5] = 0
        b[0, 3, 2] = 0
        a[0, 45, 6] = 0
        result = stitched_depth(a, b, overlap_rows=12, blend_mode="depth_gated_blend")
        self.assertEqual(result.shape, (1, 96, 39))
        np.testing.assert_allclose(result[0, [0, 42, 47, 53, 95], 0],
                                   [700, 2200, 2200 - 200 * 5 / 11, 2000, 900], rtol=1e-6)
        self.assertEqual(result[0, 45, 1], 2200)
        self.assertEqual(result[0, 45, 2], 12000)
        self.assertEqual(result[0, 45, 3], 2000)

    def test_hand_and_wall_are_not_averaged_in_either_mode(self):
        a = np.full((1, 54, 42), 1100, dtype=np.uint16)
        b = np.full_like(a, 3500)
        a[0, 42, 1] = 0
        b[0, 10, 2] = 12000
        a[0, 43, 3] = 0
        b[0, 10, 3] = 65535
        b[0, 10, 4] = 1350
        b[0, 10, 5] = 1351
        a[0, 43, 6], b[0, 10, 6] = 3500, 1100

        cut = stitched_depth(a, b, overlap_rows=21, sensor_b_dx=0)
        np.testing.assert_array_equal(cut[0, 33:43, 0], 1100)
        np.testing.assert_array_equal(cut[0, 43:54, 0], 3500)
        np.testing.assert_array_equal(cut[0, [42, 43, 43], [1, 2, 3]], [3500, 1100, 12000])

        gated = stitched_depth(a, b, overlap_rows=21, sensor_b_dx=0, blend_mode="depth_gated_blend")
        np.testing.assert_array_equal(gated[0, 33:54, 0], 1100)
        np.testing.assert_array_equal(gated[0, 43, 2:7], [1100, 12000, 1225, 1100, 1100])
        self.assertFalse(np.any(cut == 2300))
        self.assertFalse(np.any(gated == 2300))

    def test_overlap_bounds_and_single_row(self):
        a = np.full((1, 54, 42), 2000, dtype=np.uint16)
        b = np.full_like(a, 1000)
        zero = stitched_depth(a, b, overlap_rows=0, sensor_b_dx=-10)
        self.assertEqual(zero.shape, (1, 108, 32))
        np.testing.assert_array_equal(zero[:, :54], 2000)
        np.testing.assert_array_equal(zero[:, 54:], 1000)
        one = stitched_depth(a, b, overlap_rows=1, sensor_b_dx=10)
        np.testing.assert_array_equal(one[:, 53], 1000)
        one_gated = stitched_depth(a, b + 800, overlap_rows=1, sensor_b_dx=10, blend_mode="depth_gated_blend")
        np.testing.assert_array_equal(one_gated[:, 53], 1900)
        b[0, 2, 0] = 12000
        forty = stitched_depth(a, b, overlap_rows=40, sensor_b_dx=3)
        self.assertEqual(forty.shape, (1, 68, 39))
        self.assertEqual(forty[0, 16, 0], 2000)
        self.assertEqual(forty[0, 16, 1], 2000)
        self.assertIsNone(foreground_overlap_iou(a > 0, b > 0, overlap_rows=0))

    def test_overlap_search_includes_full_range(self):
        from preprocessing.preprocess import search_overlap
        a = np.ones((1, 54, 42), dtype=bool)
        scores = search_overlap(a, a)
        self.assertEqual(len(scores), 41 * 17)
        self.assertIsNone(scores[0, -8])
        self.assertEqual(scores[40, 8], 1)


class SessionTests(unittest.TestCase):
    def test_legacy_metadata_and_reported_drop_or_invalid_schema(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            take = make_session(root, "p", "squat", "good", "2026-11-27T17:22:06+05:30")
            self.assertEqual(len(scan_sessions(root)), 1)
            item = load_session(take)
            self.assertEqual(item.pairs.skew_us.tolist(), [4000] * 5)
            for updates, reason in [
                ({"capture_write_error": True}, "capture_write_error"),
                ({"depth_shape": [54, 42]}, "depth_shape"),
                ({"qa_summary": {"fragment_crc_errors": 1}}, "fragment_crc_errors"),
                ({"udp_drop_stats": {"sensor_a": {"missing": 1, "queue_dropped": 0, "sensor_missing": 0,
                                                  "frame_crc_errors": 0},
                                     "sensor_b": {"missing": 0, "queue_dropped": 0, "sensor_missing": 0,
                                                  "frame_crc_errors": 0}}}, "missing"),
            ]:
                invalid = make_session(root, "p", "squat", reason, "2026-11-27T17:22:09+05:30", changes=updates)
                with self.assertRaisesRegex(ValueError, reason):
                    load_session(invalid)

    def test_nearest_background_uses_person_and_time_and_excludes_self(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            take = make_session(root, "p", "squat", "target", "2026-11-27T17:22:06+05:30")
            near = make_session(root, "p", "idle_background", "close", "2026-11-27T17:22:07+05:30")
            far = make_session(root, "p", "idle_background", "far", "2026-11-27T17:21:01+05:30")
            other = make_session(root, "q", "idle_background", "other", "2026-11-27T17:22:06+05:30")
            sessions = [load_session(path).info for path in (near, far, other)]
            self.assertEqual(nearest_background(load_session(take).info, sessions).path, near)
            self.assertEqual(nearest_background(sessions[0], sessions).path, far)
            self.assertIsNone(nearest_background(sessions[0], [sessions[0], sessions[2]]))

    def test_windows_split_by_session_and_exclude_overlap(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp) / "raw"
            for exercise in ("squat", "idle_background", "overlap_check"):
                for idx in range(2):
                    make_session(root, "p", exercise, f"{exercise}{idx}",
                                 f"2026-11-27T17:22:0{idx}+05:30")
            out = Path(tmp) / "out"
            manifest = build_dataset(root, out, window_frames=3, stride_frames=2, use_background=True)
            self.assertEqual(manifest["split_mode"], "session")
            self.assertEqual(manifest["val_persons"], [])
            self.assertEqual(manifest["alignment"]["stitch_top_sensor"], "sensor_a")
            self.assertEqual(manifest["alignment"]["sensor_b_dx_px"], 3)
            for split in ("train", "val"):
                self.assertEqual(manifest["class_counts"][split], {"idle_background": 2, "squat": 2})
            train = manifest["splits"]["train"]
            val = manifest["splits"]["val"]
            self.assertTrue({s["session"] for s in train}.isdisjoint({s["session"] for s in val}))
            for group in (train, val):
                for item in group:
                    self.assertNotIn("overlap_check", item["session"])
                    self.assertEqual(item["window_starts"], [0, 2])
                    windows = np.load(out / item["file"], mmap_mode="r")
                    self.assertEqual(windows.shape, (2, 3, 4, 54, 42))
                    if item["class"] == "squat":
                        self.assertIn(item["background_session"], {s["session"] for s in group})
            self.assertEqual(json.loads((out / "manifest.json").read_text()), manifest)

    def test_optional_tensor_export_preserves_pair_provenance(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = make_session(root, "p", "squat", "take", "2026-11-27T17:22:06+05:30")
            session = load_session(path)
            file = root / "tensors.npz"
            export_session(session, file, DepthConfig(include_masks=False, invalid_fill=1))
            with np.load(file, allow_pickle=False) as result:
                self.assertEqual(result["dual"].shape, (5, 2, 54, 42))
                self.assertEqual(result["stitched"].shape, (5, 80, 39))
                self.assertEqual(result["stitched"].dtype, np.dtype("float32"))
                np.testing.assert_array_equal(result["timestamps_us"], session.pairs.timestamps_us)
                self.assertEqual(result["a_indices"].tolist(), list(range(5)))

    def test_stitched_export_and_windows_use_recorded_geometry_with_independent_overrides(self):
        with TemporaryDirectory() as tmp:
            root = Path(tmp) / "raw"
            path = make_session(root, "p", "squat", "take", "2026-11-27T17:22:06+05:30",
                                changes={"geometry": {"overlap_rows_px": 40, "sensor_b_dx_px": -10,
                                                      "stitch_blend_mode": "depth_gated_blend"}})
            session = load_session(path)
            self.assertEqual(session.info.geometry.stitch_blend_mode, "depth_gated_blend")
            file = root / "tensors.npz"
            export_session(session, file)
            with np.load(file, allow_pickle=False) as result:
                self.assertEqual(result["stitched"].shape, (5, 68, 32))
            out = Path(tmp) / "out"
            manifest = build_dataset(root, out, window_frames=3, representation="stitched", overlap_rows_px=0)
            record, = manifest["splits"]["train"]
            self.assertEqual(record["geometry"], {"overlap_rows_px": 0, "sensor_b_dx_px": -10,
                                                  "stitch_blend_mode": "depth_gated_blend"})
            self.assertEqual(np.load(out / record["file"]).shape, (1, 3, 108, 32))
            forced = build_dataset(root, Path(tmp) / "forced", window_frames=3, representation="stitched",
                                   stitch_blend_mode="seam_cut")
            self.assertEqual(forced["splits"]["train"][0]["geometry"],
                             {"overlap_rows_px": 40, "sensor_b_dx_px": -10, "stitch_blend_mode": "seam_cut"})



class PersonSplitTests(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name) / "raw"
        self.output = Path(directory.name) / "out"

    def make_take(self, person, exercise, session_id="take", count=32):
        return make_session(self.root, person, exercise, session_id, "2026-11-27T17:22:06+05:30", count)

    def build(self, val_persons=("person_9",)):
        return build_dataset(self.root, self.output, window_frames=32, stride_frames=8,
                             split_mode="person", val_persons=val_persons)

    def test_cli_routes_all_takes_for_two_held_out_subjects(self):
        for person in ("person_1", "person_9", "person_10"):
            for exercise in ("squat", "front_raise", "idle_background"):
                self.make_take(person, exercise)
                self.make_take(person, exercise, "take2")
        result = subprocess.run(
            [sys.executable, "-B", "-m", "preprocessing.build_windows",
             "--raw-root", str(self.root), "--output", str(self.output),
             "--split-mode", "person", "--val-persons", "person_9", "person_10",
             "--window-frames", "32", "--stride-frames", "8"],
            cwd=Path(__file__).resolve().parents[2], capture_output=True, text=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest = json.loads((self.output / "manifest.json").read_text())
        self.assertEqual(manifest["split_mode"], "person")
        self.assertEqual(set(manifest["val_persons"]), {"person_9", "person_10"})
        person_sets = {}
        for split, records in manifest["splits"].items():
            person_sets[split] = {item["session"].split("/")[0] for item in records
                                  if item["class"] != "idle_background"}
            expected_count = 2 if split == "train" else 4
            self.assertEqual(manifest["session_class_counts"][split],
                             dict.fromkeys(("squat", "front_raise", "idle_background"), expected_count))
            for item in records:
                self.assertIn(item["session"].split("/")[0], person_sets[split])
                self.assertEqual(np.load(self.output / item["file"], mmap_mode="r").shape, (1, 32, 4, 54, 42))
        self.assertTrue(person_sets["train"].isdisjoint(person_sets["val"]))
        self.assertEqual(person_sets, {"train": {"person_1"}, "val": {"person_9", "person_10"}})

    def test_cli_excludes_classes_before_person_split_and_relabels(self):
        for person in ("person_1", "person_9"):
            for exercise in ("squat", "lateral_raise", "idle_background", "overlap_check"):
                self.make_take(person, exercise)
        self.make_take("person_1", "forward_lunge")  # No matching take on the validation side.
        result = subprocess.run(
            [sys.executable, "-B", "-m", "preprocessing.build_windows",
             "--raw-root", str(self.root), "--output", str(self.output),
             "--window-frames", "32", "--split-mode", "person", "--val-persons", "person_9",
             "--exclude-classes", "forward_lunge", "idle_background"],
            cwd=Path(__file__).resolve().parents[2], capture_output=True, text=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest = json.loads((self.output / "manifest.json").read_text())
        labels = {"lateral_raise": 0, "squat": 1}
        self.assertEqual(manifest["class_labels"], labels)
        self.assertEqual(manifest["excluded_classes"], ["forward_lunge", "idle_background", "overlap_check"])
        self.assertEqual(len(manifest["excluded"]), 5)
        self.assertTrue(all(take["reason"] == "excluded class" for take in manifest["excluded"]))
        for split, records in manifest["splits"].items():
            self.assertEqual({item["class"]: item["label"] for item in records}, labels)
            self.assertEqual(manifest["class_counts"][split], dict.fromkeys(labels, 1))
            self.assertEqual({file.parent.name for file in (self.output / split).rglob("*.npy")}, set(labels))

    def test_one_sided_background_is_shared_without_reusing_takes(self):
        for person in ("person_1", "person_9"):
            self.make_take(person, "squat")
        for session_id in ("one", "two", "three"):
            self.make_take("person_1", "idle_background", session_id)
        manifest = self.build()
        train, val = (manifest["splits"][split] for split in ("train", "val"))
        self.assertEqual({item["session"] for item in val if item["class"] != "idle_background"},
                         {"person_9/squat/take"})
        self.assertEqual(sum(item["class"] == "idle_background" for item in train), 2)
        self.assertEqual(sum(item["class"] == "idle_background" for item in val), 1)
        self.assertEqual({item["session"] for item in train} & {item["session"] for item in val}, set())

    def test_reports_classes_missing_from_both_sides_before_writing(self):
        self.make_take("person_1", "squat")
        self.make_take("person_9", "squat", count=30)
        self.make_take("person_9", "front_raise")
        for person in ("person_1", "person_9"):
            self.make_take(person, "idle_background")
        with self.assertRaisesRegex(ValueError, r"train: front_raise.*val: squat"):
            self.build()
        self.assertFalse(self.output.exists())

    def test_requires_two_eligible_background_takes(self):
        for person in ("person_1", "person_9"):
            self.make_take(person, "squat")
        for background_count in (0, 1):
            with self.subTest(background_count=background_count):
                if background_count:
                    self.make_take("person_1", "idle_background")
                with self.assertRaisesRegex(ValueError, "at least two.*idle_background"):
                    self.build()
                self.assertFalse(self.output.exists())

    def test_requires_explicit_known_validation_people(self):
        for person in ("person_1", "person_9"):
            self.make_take(person, "squat")
            self.make_take(person, "idle_background")
        with self.assertRaisesRegex(ValueError, "--val-persons"):
            self.build(())
        with self.assertRaisesRegex(ValueError, "person_99"):
            self.build(("person_99",))
        with self.assertRaisesRegex(ValueError, "--val-persons"):
            build_dataset(self.root, self.output, val_persons=("person_9",))
        self.assertFalse(self.output.exists())


@unittest.skipUnless(os.environ.get("VL53_RAW_SESSIONS"), "set VL53_RAW_SESSIONS to run against recordings")
class RecordedSessionTests(unittest.TestCase):
    def test_overlap_take_favors_positive_shift(self):
        root = Path(os.environ["VL53_RAW_SESSIONS"])
        idle = root / "person_1/idle_background/20261127_172146_person_1_idle_background"
        overlap = load_session(root / "person_1/overlap_check/20261127_172206_person_1_overlap_check")
        a_mask, b_mask = (preprocess_depth(depth, background=reference)[1]
                          for depth, reference in zip(overlap.aligned_depth(), session_backgrounds(idle)))
        scores = {dx: foreground_overlap_iou(a_mask, b_mask, overlap_rows=12, sensor_b_dx=dx) for dx in (-3, 0, 3)}
        self.assertGreater(scores[3], .90)
        self.assertGreater(scores[3], max(scores[-3], scores[0]))

    def test_two_recorded_sessions_and_rendered_formats(self):
        from PIL import Image
        root = Path(os.environ["VL53_RAW_SESSIONS"])
        idle = load_session(root / "person_1/idle_background/20261127_172146_person_1_idle_background")
        overlap = load_session(root / "person_1/overlap_check/20261127_172206_person_1_overlap_check")
        self.assertEqual((len(idle.a_depth), len(idle.b_depth)), (118, 117))
        self.assertEqual((len(overlap.a_depth), len(overlap.b_depth)), (130, 130))
        self.assertGreater(len(overlap.pairs.a_indices), 120)
        self.assertLessEqual(int(overlap.pairs.skew_us.max()), 50_000)
        with TemporaryDirectory() as tmp:
            for ext in ("png", "gif"):
                output = Path(tmp) / f"example.{ext}"
                render_session(overlap, output, frames=4)
                with Image.open(output) as picture:
                    self.assertEqual(picture.format, ext.upper())
                    self.assertEqual(picture.n_frames, 4 if ext == "gif" else 1)
