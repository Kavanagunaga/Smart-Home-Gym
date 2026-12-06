from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

from npu_uart import NpuLogWatcher, parse_npu_line


def uart_line(win=85, exercise=b"6:idle_background"):
    return (b"[NPU LIVE] win=%d class=%s prob=0.824 infer_ms=69.669 "
            b"heap_used=478308 heap_peak=478308 heap_capacity=491520 "
            b"encode_us=18060 step_us=45000 dropped=0 queue_drops=2\r\n") % (win, exercise)


def append(path, data):
    with path.open("ab") as output:
        output.write(data)


class NpuParserTests(unittest.TestCase):
    def test_parses_uart_fields_with_numeric_types(self):
        self.assertEqual(parse_npu_line(uart_line()), {
            "win": 85, "class_id": 6, "class_name": "idle_background", "prob": .824, "infer_ms": 69.669,
            "heap_used": 478308, "heap_peak": 478308, "heap_capacity": 491520,
            "encode_us": 18060, "step_us": 45000, "dropped": 0, "queue_drops": 2,
            "reps": None,
        })

    def test_parses_rep_count_including_zero(self):
        for count in (0, 12):
            line = uart_line().rstrip() + f" reps={count}\r\n".encode()
            self.assertEqual(parse_npu_line(line)["reps"], count)
        self.assertIsNone(parse_npu_line(uart_line().rstrip() + b" reps=-1"))

    def test_parses_hold_seconds_for_both_model_classes(self):
        for exercise in (b"5:goblet_squat_hold", b"13:static_lunge_hold"):
            line = uart_line(exercise=exercise).rstrip() + b" reps=0 hold_s=12.345\r\n"
            prediction = parse_npu_line(line)
            self.assertEqual(prediction["reps"], 0)
            self.assertEqual(prediction["hold_s"], 12.345)
            self.assertEqual(parse_npu_line(line.replace(b"12.345", b"0.000"))["hold_s"], 0)
            self.assertIsNone(parse_npu_line(line.replace(b"12.345", b"nan")))

    def test_ignores_non_prediction_incomplete_and_invalid_lines(self):
        for line in (b"[NPU READY] input=0x34200000", uart_line()[:-16],
                     uart_line().replace(b"0.824", b"1.824"), uart_line().replace(b"69.669", b"nan")):
            with self.subTest(line=line):
                self.assertIsNone(parse_npu_line(line))


class NpuWatcherTests(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.runs = Path(temp.name)

    def make_log(self, run):
        log = self.runs / run / "uart.log"
        log.parent.mkdir()
        log.touch()
        return log

    def test_switches_to_newest_run_and_discards_prior_history(self):
        watcher = NpuLogWatcher(self.runs)
        old = self.make_log("20261204-133250-early")
        watcher.poll()
        append(old, uart_line())
        watcher.poll()
        self.assertTrue(watcher.snapshot()["connected"])

        new = self.make_log("20261204-133310-later")
        watcher.poll()
        self.assertEqual(watcher.snapshot(), {"prediction": None, "history": [], "connected": False, "stale": False})
        append(new, uart_line(1, b"3:forward_lunge"))
        append(old, uart_line(86))  # Late writes to the old run cannot reclaim the live panel.
        watcher.poll()
        state = watcher.snapshot()
        self.assertTrue(state["connected"])
        self.assertEqual(state["prediction"]["win"], 1)
        self.assertEqual(state["history"], [{"win": 1, "class_id": 3, "class_name": "forward_lunge"}])

    def test_marks_saved_prediction_stale_and_tracks_new_lines_for_three_seconds(self):
        log = self.make_log("20261204-133250-latest")
        append(log, uart_line(1))
        watcher = NpuLogWatcher(self.runs)
        with patch("npu_uart.time.monotonic", return_value=10.0) as monotonic:
            watcher.poll()
            self.assertTrue(watcher.snapshot()["stale"])  # History read during startup.
            append(log, uart_line(2))
            watcher.poll()
            monotonic.return_value = 13.0
            self.assertTrue(watcher.snapshot()["connected"])
            monotonic.return_value = 13.01
            append(log, b"[DUAL FRAME] unrelated line\n")
            watcher.poll()
            state = watcher.snapshot()
            self.assertFalse(state["connected"])
            self.assertTrue(state["stale"])
            self.assertEqual(state["prediction"]["win"], 2)
            self.assertTrue(state["prediction"]["updated_at"].endswith("+00:00"))
            append(log, uart_line(3))
            watcher.poll()
            self.assertTrue(watcher.snapshot()["connected"])
            self.assertFalse(watcher.snapshot()["stale"])

    def test_explicit_log_handles_partial_lines_and_caps_transitions(self):
        self.make_log("20261204-133250-automatic")
        override = self.runs / "pinned.log"
        override.touch()
        watcher = NpuLogWatcher(self.runs, override)
        watcher.poll()
        data = uart_line(1)
        append(override, data[:32])
        watcher.poll()
        self.assertIsNone(watcher.snapshot()["prediction"])
        append(override, data[32:] + uart_line(2))
        watcher.poll()
        self.assertEqual([item["win"] for item in watcher.snapshot()["history"]], [1])
        for win in range(3, 10):
            append(override, uart_line(win, b"3:forward_lunge" if win % 2 else b"6:idle_background"))
        watcher.poll()
        self.assertEqual([item["win"] for item in watcher.snapshot()["history"]], list(range(9, 3, -1)))

    def test_truncation_resets_stale_prediction_and_history(self):
        log = self.make_log("20261204-133250-restarted")
        watcher = NpuLogWatcher(self.runs)
        watcher.poll()
        append(log, uart_line())
        watcher.poll()
        log.write_bytes(b"[NPU READY] restarted\n")
        watcher.poll()
        self.assertIsNone(watcher.snapshot()["prediction"])
        self.assertEqual(watcher.snapshot()["history"], [])

    def test_rep_updates_are_published_without_changing_history(self):
        log = self.make_log("20261204-133250-reps")
        watcher = NpuLogWatcher(self.runs)
        watcher.poll()
        for win, count in ((1, 0), (2, 1), (3, 2)):
            append(log, uart_line(win, b"3:forward_lunge").rstrip() + f" reps={count}\r\n".encode())
            watcher.poll()
            self.assertEqual(watcher.snapshot()["prediction"]["reps"], count)
        self.assertEqual(len(watcher.snapshot()["history"]), 1)

    def test_hold_resets_do_not_inherit_seconds_from_previous_prediction(self):
        log = self.make_log("20261204-133250-holds")
        watcher = NpuLogWatcher(self.runs)
        watcher.poll()
        append(log, uart_line(1, b"5:goblet_squat_hold").rstrip() + b" reps=0 hold_s=3.500\n")
        watcher.poll()
        self.assertEqual(watcher.snapshot()["prediction"]["hold_s"], 3.5)
        append(log, uart_line(2, b"13:static_lunge_hold").rstrip() + b" reps=0 hold_s=0.000\n")
        watcher.poll()
        self.assertEqual(watcher.snapshot()["prediction"]["hold_s"], 0)
        append(log, uart_line(3, b"3:forward_lunge").rstrip() + b" reps=1\n")
        watcher.poll()
        self.assertNotIn("hold_s", watcher.snapshot()["prediction"])


if __name__ == "__main__":
    unittest.main()
