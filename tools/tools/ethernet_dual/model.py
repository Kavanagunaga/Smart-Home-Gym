"""Independent acquisition and visible presentation histories."""
from collections import deque

SENSOR_PANELS = ((0, 'Sensor B · CN6 · I3C2'), (1, 'Sensor A · Arduino · I3C1'))
STALE_SECONDS = 1
RATE_WINDOW = 2


class SensorMetrics:
    def __init__(self):
        self.latest = self.displayed = None
        self.received = self.presentations = 0
        self.capture = deque(maxlen=256)
        self.paint = deque(maxlen=256)

    def observe(self, frame):
        self.received += 1
        if (self.latest is not None and self.latest.session == frame.session
            and frame.sequence <= self.latest.sequence):
            return
        if self.latest is not None and self.latest.session != frame.session:
            self.capture.clear()
        self.latest = frame
        if not self.capture or frame.timestamp_us > self.capture[-1][0]:
            self.capture.append((frame.timestamp_us, frame.frame_id))

    def present(self, frame, now):
        identity = (frame.session, frame.sequence)
        if self.displayed == identity:
            return
        self.displayed = identity
        self.presentations += 1
        self.paint.append((now, self.presentations))

    def age(self, now):
        return None if self.latest is None else max(0, now - self.latest.received_ns / 1e9)

    def acquisition_fps(self, now):
        age = self.age(now)
        if age is None or age >= STALE_SECONDS or len(self.capture) < 2:
            return 0.0
        end, counter = self.capture[-1]
        start, first = next((t, n) for t, n in self.capture if end-t <= RATE_WINDOW * 1e6)
        delta = (counter - first) & 0xffffffff
        return delta * 1e6 / (end-start) if end > start and delta < 0x80000000 else 0.0

    def displayed_fps(self, now):
        if not self.paint or now-self.paint[-1][0] >= STALE_SECONDS:
            return 0.0
        recent = [(t, n) for t, n in self.paint if now-t <= RATE_WINDOW]
        start, first = recent[0]
        end, count = recent[-1]
        return (count-first) / (end-start) if end > start else 0.0
