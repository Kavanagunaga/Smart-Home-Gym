"""Read live STM32N6 predictions from the RAM-load runner's UART log."""

from collections import deque
from datetime import datetime, timezone
import math
import os
import re
from threading import Lock
import time


POLL_SECONDS = 0.2
STALE_SECONDS = 3
READ_BYTES = 64 * 1024
MAX_LINE_BYTES = 1024
DECIMAL = rb"[0-9]+(?:\.[0-9]+)?"
PREDICTION = re.compile(
    rb"\[NPU LIVE\] win=(?P<win>[0-9]+) class=(?P<class_id>[0-9]+):(?P<class_name>[A-Za-z0-9_-]+)"
    rb" prob=(?P<prob>" + DECIMAL + rb") infer_ms=(?P<infer_ms>" + DECIMAL + rb")"
    rb" heap_used=(?P<heap_used>[0-9]+) heap_peak=(?P<heap_peak>[0-9]+)"
    rb" heap_capacity=(?P<heap_capacity>[0-9]+) encode_us=(?P<encode_us>[0-9]+)"
    rb" step_us=(?P<step_us>[0-9]+) dropped=(?P<dropped>[0-9]+) queue_drops=(?P<queue_drops>[0-9]+)"
    rb"(?: reps=(?P<reps>[0-9]+))?"
    rb"(?: hold_s=(?P<hold_s>" + DECIMAL + rb"))?"
)


def parse_npu_line(line):
    """Return a prediction from a complete UART line, or None for other output."""
    match = PREDICTION.fullmatch(line.strip()) if len(line) <= MAX_LINE_BYTES else None
    if match is None:
        return None
    fields = match.groupdict()
    class_name = fields.pop("class_name").decode("ascii")
    prob = float(fields.pop("prob"))
    infer_ms = float(fields.pop("infer_ms"))
    hold_s = fields.pop("hold_s")
    if not (0 <= prob <= 1 and math.isfinite(infer_ms)):
        return None
    result = {key: int(value) if value is not None else None for key, value in fields.items()} | {
        "class_name": class_name, "prob": prob, "infer_ms": infer_ms,
    }
    if hold_s is not None:
        seconds = float(hold_s)
        if not math.isfinite(seconds):
            return None
        result["hold_s"] = seconds
    return result


class NpuLogWatcher:
    def __init__(self, runs, uart_log=None):
        self.runs = runs
        self.uart_log = uart_log
        self.identity = None
        self.offset = 0
        self.partial = b""
        self.lock = Lock()
        self.prediction = None
        self.last_seen = None
        self.history = deque(maxlen=6)

    def newest_log(self):
        if self.uart_log is not None:
            return self.uart_log
        candidates = []
        for log in self.runs.glob("*/uart.log"):
            try:
                if log.is_file():
                    # Run folders start with the launch time. Appending to an
                    # older UART file must not switch the watcher back to it.
                    candidates.append((log.parent.name[:15], log.parent.stat().st_mtime_ns, log))
            except OSError:
                continue
        return max(candidates)[2] if candidates else None

    def poll(self):
        try:
            path = self.newest_log()
            if path is None:
                return
            with path.open("rb") as uart:
                stat = os.fstat(uart.fileno())
                identity = (path, stat.st_dev, stat.st_ino)
                switched = identity != self.identity or stat.st_size < self.offset
                if switched:
                    self.offset = max(0, stat.st_size - READ_BYTES)
                    self.partial = b""
                uart.seek(self.offset)
                if switched and self.offset:
                    uart.readline(READ_BYTES)  # Discard the first, potentially partial line.
                data = uart.read(READ_BYTES)
                self.offset = uart.tell()
                self.identity = identity
        except OSError:
            # A runner can create, remove, or replace a file during a poll.
            return

        *lines, partial = (self.partial + data).split(b"\n")
        self.partial = partial if len(partial) <= MAX_LINE_BYTES else b""
        predictions = [prediction for line in lines if (prediction := parse_npu_line(line)) is not None]
        if not switched and not predictions:
            return

        # UART lines carry no host timestamp. Seed the display from the log
        # but wait for an appended prediction before declaring the source live.
        updated_at = (datetime.fromtimestamp(stat.st_mtime, timezone.utc) if switched
                      else datetime.now(timezone.utc)).isoformat(timespec="milliseconds")
        with self.lock:
            if switched:
                self.prediction = self.last_seen = None
                self.history.clear()
            for prediction in predictions:
                entry = {key: prediction[key] for key in ("win", "class_id", "class_name")}
                if not self.history or self.history[-1]["class_name"] != entry["class_name"]:
                    self.history.append(entry)
                self.prediction = prediction | {"updated_at": updated_at}
            if predictions and not switched:
                self.last_seen = time.monotonic()

    def run(self, stop):
        while not stop.is_set():
            self.poll()
            stop.wait(POLL_SECONDS)

    def snapshot(self):
        with self.lock:
            connected = self.last_seen is not None and time.monotonic() - self.last_seen <= STALE_SECONDS
            return {
                "prediction": self.prediction,
                "history": list(reversed(self.history)),
                "connected": connected,
                "stale": self.prediction is not None and not connected,
            }
