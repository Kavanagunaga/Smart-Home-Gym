"""Keep ONNX execution off the depth-source thread."""

import logging
import threading

from preprocessing.onnx_classifier import CausalWindowSmoother


LOG = logging.getLogger("uvicorn.error")


class LiveInference:
    def __init__(self, buffer, classifier):
        if buffer.input_shape != classifier.input_shape:
            raise ValueError("live window shape differs from the model input")
        self._buffer = buffer
        self._classifier = classifier
        self._smoother = CausalWindowSmoother(num_classes=len(classifier.labels))
        self._ready = threading.Condition()
        self._generation = 0
        self._closed = False
        self._pending = None
        self._prediction = None
        self._error = False

    def start(self):
        self._closed = False
        self._worker = threading.Thread(target=self._run, name="onnx-inference")
        self._worker.start()

    def close(self):
        with self._ready:
            self._closed = True
            self._ready.notify()
        self._worker.join()

    def reset(self):
        with self._ready:
            self._generation += 1
            self._buffer.reset()
            self._smoother.reset()
            self._pending = None
            self._prediction = None
            self._error = False

    def push_frame(self, sensor, depth, ts_us):
        with self._ready:
            windows = self._buffer.push_frame(sensor, depth, ts_us)
            if windows:
                # A slow inference never holds up capture or builds a stale queue.
                self._pending = (self._generation, windows[-1])
                self._ready.notify()

    def snapshot(self, both_connected):
        with self._ready:
            if not both_connected:
                status = "waiting"
            elif self._error:
                status = "error"
            elif self._prediction is None:
                status = "warming_up"
            else:
                status = "ready"
            return dict(status=status, provider=self._classifier.provider,
                        paired_frames=min(self._buffer.paired_frames, self._buffer.window_frames),
                        window_frames=self._buffer.window_frames,
                        prediction=self._prediction if status == "ready" else None)

    def _run(self):
        while True:
            with self._ready:
                self._ready.wait_for(lambda: self._closed or self._pending is not None)
                if self._closed:
                    return
                generation, window = self._pending
                self._pending = None
            try:
                logits, elapsed = self._classifier.run(window)
                with self._ready:
                    if generation == self._generation:
                        result = self._smoother.update(logits[0], elapsed)
                        self._prediction = self._classifier.describe(result)
                        self._error = False
            except Exception:
                LOG.exception("Live ONNX inference failed")
                with self._ready:
                    if generation == self._generation:
                        self._prediction = None
                        self._error = True
                        self._smoother.reset()
