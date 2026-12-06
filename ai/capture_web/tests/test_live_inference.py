from pathlib import Path
from tempfile import TemporaryDirectory
import threading
import time
import unittest

import numpy as np

from live_inference import LiveInference
from preprocessing.realtime import RealtimeWindowBuffer
from server import Capture, Dataset, Labels, SHAPE


class BlockingClassifier:
    labels = ("one", "two", "three")
    provider = "test"
    input_shape = (1, 1, 4, 54, 42)

    def __init__(self):
        self.entered = threading.Event()
        self.release = threading.Event()
        self.calls = 0

    def run(self, _window):
        self.calls += 1
        if self.calls == 1:
            self.entered.set()
            if not self.release.wait(3):
                raise TimeoutError("test did not release classifier")
            return np.array([[10., 0., 0.]]), 2.
        return np.array([[0., 10., 0.]]), 1.

    def describe(self, prediction):
        return {"label": self.labels[prediction.smoothed_prediction], "confidence": prediction.confidence}


class CaptureInferenceTests(unittest.TestCase):
    def test_start_discards_in_flight_prediction_and_stop_clears_smoothing(self):
        classifier = BlockingClassifier()
        live = LiveInference(RealtimeWindowBuffer(1, 1), classifier)
        with TemporaryDirectory() as temp:
            capture = Capture(Dataset(Path(temp)), mock=True, inference=live)
            depth = np.full(SHAPE, 500, np.uint16)

            def pair(ts, frame_id):
                now = time.monotonic_ns()
                capture.frame(0, depth, ts, frame_id, now)
                capture.frame(1, depth, ts, frame_id, now)

            def prediction():
                return capture.snapshot([-1, -1])["inference"]["prediction"]

            live.start()
            try:
                pair(0, 1)
                pair(150_000, 2)
                self.assertTrue(classifier.entered.wait(2))
                capture.start(Labels(person="person_1", exercise="idle_background"))
                self.assertIsNone(prediction())
                pair(200_000, 3)
                pair(350_000, 4)
                classifier.release.set()
                timeout = time.monotonic() + 2
                while prediction() is None and time.monotonic() < timeout:
                    time.sleep(.005)
                self.assertEqual(classifier.calls, 2)
                self.assertEqual(prediction()["label"], "two")
                self.assertGreater(prediction()["confidence"], .99)
                capture.stop()
                self.assertIsNone(prediction())
                self.assertEqual(live.snapshot(True)["paired_frames"], 0)
            finally:
                classifier.release.set()
                live.close()


if __name__ == "__main__":
    unittest.main()
