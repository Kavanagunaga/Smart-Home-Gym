"""Local dual VL53L9CX viewer and dataset recorder."""
import argparse
import asyncio
import base64
from bisect import bisect_left
from collections import deque
from contextlib import asynccontextmanager
import csv
from datetime import datetime
from heapq import heappop, heappush
from html import escape
import json
import logging
import os
from pathlib import Path
import re
import shutil
import struct
import sys
import tempfile
import threading
import time
from typing import Literal

from fastapi import FastAPI, HTTPException, Request, WebSocket, WebSocketDisconnect
from fastapi.responses import HTMLResponse, JSONResponse
import numpy as np
from pydantic import BaseModel, Field
from starlette.middleware.trustedhost import TrustedHostMiddleware
import uvicorn

if __package__:
    from .npu_uart import NpuLogWatcher
else:
    from npu_uart import NpuLogWatcher

APP_DIR = Path(__file__).resolve().parent
AI_DIR = APP_DIR.parent
PROJECT = AI_DIR.parent
DATASETS = AI_DIR / "datasets"
PRODUCTION = AI_DIR / "reports/training/prod_10p_16cls_stitched3ch_k6_ema_20261203"
LOCAL_MODEL = AI_DIR / "reports/training/multiperson_16cls_stable/model.onnx"
LOCAL_MANIFEST = AI_DIR / "generated/vl53l9_windows/manifest.json"
if LOCAL_MODEL.is_file() and LOCAL_MANIFEST.is_file():
    DEFAULT_MODEL, DEFAULT_MANIFEST = LOCAL_MODEL, LOCAL_MANIFEST
else:
    DEFAULT_MODEL = PRODUCTION / "int8_dryrun/model_int8_qdq.onnx"
    DEFAULT_MANIFEST = PRODUCTION / "manifest_snapshot.json"
FIRMWARE = Path(os.environ.get("FIRMWARE_ROOT") or
                PROJECT / "tools/STSW-IMG054/vl53l9-nucleo-n657-fmw-1.1.1").expanduser()
NPU_RUNS = FIRMWARE / "platform/FSBL/ranging_multi_i3c_cn2_npu/build/runs"
SHAPE = (42, 54)
SENSORS = ("sensor_b", "sensor_a")
INVALID = 12000
RECORD_HEADER = struct.Struct("<QIQ")
RECORD = np.dtype([
    ("ts_us", "<u8"), ("frame_id", "<u4"), ("rx_ns", "<u8"), ("depth", "<u2", SHAPE),
])
GEOMETRY = {
    "portrait_transform": "np.rot90(depth, k=-1, axes=(-2, -1))",
    "overlap_rows_px": 28,
    "sensor_b_dx_px": 3,
    "stitch_blend_mode": "seam_cut",
    "max_pair_skew_ms": 50,
    "sensor_b_bus": "I3C2_CN2_PH7_PH8",
    "stitch_top_sensor": "sensor_a",
}
UDP_DROP_KEYS = ("missing", "queue_dropped", "sensor_missing", "expired", "evicted", "conflicts")
DROP_KEYS = (*UDP_DROP_KEYS, "frame_crc_errors")
PACKET_CRC_KEYS = ("fragment_crc_errors", "status_crc_errors")
FIELDS = ("id", "person", "category", "exercise", "notes", "portrait_view", "started_at", "stopped_at",
          "duration_s", "sensor_b_frames", "sensor_a_frames", "source")
LEGACY_FIELDS = tuple(field for field in FIELDS if field != "category")
SLUG = re.compile(r"[A-Za-z0-9][A-Za-z0-9_-]{0,63}")
LOG = logging.getLogger("uvicorn.error")

EXERCISE_GROUPS = (
    ("system", "System", (
        ("idle_background", "Idle / Background"),
    )),
    ("chest_push", "Chest / Push", (
        ("chest_press", "Chest press"),
        ("chest_fly", "Chest fly"),
    )),
    ("arm_curl", "Arm / Curl", (
        ("wrist_curl", "Wrist curl"),
        ("biceps_curl", "Biceps curl"),
        ("cross_body_hammer_curl", "Cross-body hammer curl"),
        ("lateral_drag_curl", "Lateral / drag curl"),
    )),
    ("shoulder", "Shoulder", (
        ("lateral_raise", "Lateral raise"),
        ("front_raise", "Front raise"),
        ("y_raise", "Y raise"),
        ("shoulder_press", "Shoulder press"),
    )),
    ("legs", "Legs", (
        ("squat", "Squat"),
        ("forward_lunge", "Forward lunge"),
        ("straight_leg_deadlift_glute_bridge", "Straight-leg deadlift / Glute bridge"),
    )),
    ("static_holds", "Static holds", (
        ("goblet_squat_hold", "Goblet squat hold"),
        ("static_lunge_hold", "Static lunge hold"),
    )),
    ("back_rows_pull", "Back (Rows & Pull)", (
        ("reverse_fly", "Reverse fly"),
    )),
)
CATEGORY_BY_EXERCISE = {
    exercise: category
    for category, _, options in EXERCISE_GROUPS
    for exercise, _ in options
}
LEGACY_CATEGORIES = {**CATEGORY_BY_EXERCISE, "bicep_curl": "arm_curl", "deadlift": "legs"}


class Labels(BaseModel):
    person: str = Field(default="person_1", max_length=64)
    category: str | None = Field(default=None, max_length=64)
    exercise: str = Field(max_length=64)
    notes: str = Field(default="", max_length=1000)
    portrait_view: bool = False
    overlap_rows_px: int = Field(default=GEOMETRY["overlap_rows_px"], ge=0, le=40, strict=True)
    sensor_b_dx_px: int = Field(default=GEOMETRY["sensor_b_dx_px"], ge=-10, le=10, strict=True)
    stitch_blend_mode: Literal["seam_cut", "depth_gated_blend"] = GEOMETRY["stitch_blend_mode"]


class SessionID(BaseModel):
    id: str = Field(max_length=300)


def label(value):
    value = "_".join(value.split())
    if not SLUG.fullmatch(value):
        raise HTTPException(422, "Use letters, numbers, spaces, underscores, or hyphens in names.")
    return value


def exercise_options():
    groups = []
    for category, title, entries in EXERCISE_GROUPS:
        options = "".join(f'<option value="{escape(slug)}">{escape(name)}</option>' for slug, name in entries)
        groups.append(f'<optgroup label="{escape(title)}" data-category="{escape(category)}">{options}</optgroup>')
    return "\n".join(groups)


def depth_to_u16(raw):
    depth = np.frombuffer(raw, dtype="<f4").reshape(SHAPE)
    valid = np.isfinite(depth) & (depth > 0) & (depth < INVALID)
    result = np.full(SHAPE, INVALID, dtype="<u2")
    result[valid] = np.clip(np.rint(depth[valid]), 1, INVALID - 1)
    return result


def _nearest_index(ordered, timestamp):
    right = bisect_left(ordered, timestamp)
    if right and (right == len(ordered) or timestamp - ordered[right - 1] <= ordered[right] - timestamp):
        return right - 1
    return right


def pair_timestamp_skews(ts_a, ts_b, max_skew_us=None):
    """Pair the closest available A/B timestamps first, breaking ties by time."""
    if max_skew_us is None:
        max_skew_us = GEOMETRY["max_pair_skew_ms"] * 1000
    frames = sorted((int(ts), sensor) for sensor, timestamps in enumerate((ts_a, ts_b)) for ts in timestamps)
    count = len(frames)
    previous = list(range(-1, count - 1))
    following = list(range(1, count + 1))
    candidates = []

    def queue_pair(left, right):
        left_ts, left_sensor = frames[left]
        right_ts, right_sensor = frames[right]
        skew = right_ts - left_ts
        if left_sensor != right_sensor and skew <= max_skew_us:
            heappush(candidates, (skew, left, right))

    # A closest pair must be adjacent among the unmatched timestamps.
    for left in range(count - 1):
        queue_pair(left, left + 1)

    skews = []
    while candidates:
        skew, left, right = heappop(candidates)
        if following[left] != right:
            continue
        skews.append(skew)
        before, after = previous[left], following[right]
        following[left] = following[right] = -1
        if before >= 0:
            following[before] = after
        if after < count:
            previous[after] = before
            if before >= 0:
                queue_pair(before, after)
    return skews


def _valid_pixel_pct(depth):
    if not depth.size:
        return None
    valid = 0
    for start in range(0, len(depth), 128):
        block = depth[start:start + 128]
        valid += int(np.count_nonzero((block > 0) & (block < INVALID)))
    return round(100 * valid / depth.size, 2)


def summarize_qa(values, duration_s, udp_drop_stats, packet_crc_errors, capture_write_error):
    """Summarize the raw saved arrays using the take duration and observed transport events."""
    limit = GEOMETRY["max_pair_skew_ms"] * 1000
    ts_a, ts_b = values["sensor_a_ts_us"], values["sensor_b_ts_us"]
    paired = pair_timestamp_skews(ts_a, ts_b, limit)
    a, b = sorted(map(int, ts_a)), sorted(map(int, ts_b))
    # Window violations must also be checked among frames rejected from pairing.
    nearest = ([abs(ts - other[_nearest_index(other, ts)]) for stream, other in ((a, b), (b, a))
                for ts in stream] if a and b else [])
    outside = sum(skew > limit for skew in nearest)
    warnings = []
    if any(stats.get(key, 0) > 0 for stats in udp_drop_stats.values() for key in UDP_DROP_KEYS):
        warnings.append("udp_drop")
    if any(packet_crc_errors.values()) or any(stats.get("frame_crc_errors", 0) for stats in udp_drop_stats.values()):
        warnings.append("crc_error")
    if capture_write_error:
        warnings.append("capture_write_error")
    if outside:
        warnings.append("skew_over_limit")
    if not a or not b:
        warnings.append("missing_sensor")
    return {
        "status": "warn" if warnings else "pass",
        "warnings": warnings,
        "paired_frames": len(paired),
        "median_skew_ms": float(np.median(paired)) / 1000 if paired else None,
        "max_skew_ms": max(paired) / 1000 if paired else None,
        "max_nearest_skew_ms": max(nearest) / 1000 if nearest else None,
        "out_of_window_frames": outside,
        **{key: packet_crc_errors.get(key, 0) for key in PACKET_CRC_KEYS},
        "sensors": {
            sensor: {
                "effective_fps": round(len(values[f"{sensor}_ts_us"]) / duration_s, 2) if duration_s > 0 else 0,
                "valid_pixel_pct": _valid_pixel_pct(values[f"{sensor}_depth"]),
            }
            for sensor in SENSORS
        },
    }


class Dataset:
    def __init__(self, root):
        self.root = root.resolve()
        self.raw = self.root / "raw_sessions"
        self.manifest = self.root / "manifest.csv"
        self.lock = threading.Lock()

    def destination(self, session_id):
        parts = session_id.split("/")
        if len(parts) != 3 or any(not SLUG.fullmatch(part) for part in parts[:2]):
            raise HTTPException(404, "Take not found.")
        person, exercise, name = parts
        if not re.fullmatch(r"\d{8}_\d{6}_" + re.escape(f"{person}_{exercise}"), name):
            raise HTTPException(404, "Take not found.")
        path = self.raw / person / exercise / name
        if path != path.resolve():
            raise HTTPException(409, "A session path points through a symbolic link.")
        return path

    def _rows(self):
        if not self.manifest.exists():
            return []
        with self.manifest.open(encoding="utf-8", newline="") as handle:
            reader = csv.DictReader(handle)
            if reader.fieldnames == list(LEGACY_FIELDS):
                return [dict(row, category=LEGACY_CATEGORIES.get(row["exercise"], "custom")) for row in reader]
            if reader.fieldnames not in (None, list(FIELDS)):
                raise HTTPException(409, "The existing manifest.csv has a different format.")
            return list(reader)

    def recent(self):
        with self.lock:
            rows = self._rows()[::-1]
            for row in rows:
                try:
                    metadata = self.destination(row["id"]) / "metadata.json"
                    record = json.loads(metadata.read_text(encoding="utf-8"))
                except (OSError, ValueError, HTTPException):
                    continue
                if isinstance(record, dict) and isinstance(record.get("qa_summary"), dict):
                    row["qa_summary"] = record["qa_summary"]
            return rows

    def _write(self, rows):
        temporary = None
        try:
            with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="", dir=self.root,
                                             prefix=".manifest-", delete=False) as handle:
                temporary = Path(handle.name)
                writer = csv.DictWriter(handle, fieldnames=FIELDS)
                writer.writeheader()
                writer.writerows(rows)
            temporary.replace(self.manifest)
        finally:
            if temporary is not None:
                temporary.unlink(missing_ok=True)

    def publish(self, output, row):
        with self.lock:
            rows = self._rows()
            path = self.destination(row["id"])
            if path.exists() or any(entry["id"] == row["id"] for entry in rows):
                raise HTTPException(409, "A take already exists for this label and start time.")
            path.parent.mkdir(parents=True, exist_ok=True)
            output.rename(path)
            try:
                self._write([*rows, row])
            except Exception:
                path.rename(output)
                raise

    def delete(self, session_id):
        with self.lock:
            rows = self._rows()
            path = self.destination(session_id)
            kept = [entry for entry in rows if entry["id"] != session_id]
            if len(kept) == len(rows) or not path.is_dir():
                raise HTTPException(404, "Take not found.")
            trash = Path(tempfile.mkdtemp(dir=self.root, prefix=".deleting-"))
            moved = trash / path.name
            try:
                path.rename(moved)
            except OSError:
                trash.rmdir()
                raise
            try:
                self._write(kept)
            except Exception:
                moved.rename(path)
                trash.rmdir()
                raise
            shutil.rmtree(trash)


class Take:
    def __init__(self, dataset, labels, source, drops, packet_crc_errors=None):
        self.person = label(labels.person)
        self.exercise = label(labels.exercise).lower()
        self.category = CATEGORY_BY_EXERCISE.get(self.exercise, "custom")
        if labels.category is not None and labels.category != self.category:
            raise HTTPException(422, "Choose the listed option for a known exercise or enter a new custom name.")
        self.notes = labels.notes.strip()
        self.portrait_view = labels.portrait_view
        self.geometry = dict(GEOMETRY, overlap_rows_px=labels.overlap_rows_px, sensor_b_dx_px=labels.sensor_b_dx_px,
                             stitch_blend_mode=labels.stitch_blend_mode)
        self.source = source
        self.started_at = datetime.now().astimezone()
        self.started_ns = time.monotonic_ns()
        name = f"{self.started_at:%Y%m%d_%H%M%S}_{self.person}_{self.exercise}"
        self.id = f"{self.person}/{self.exercise}/{name}"
        if dataset.destination(self.id).exists():
            raise HTTPException(409, "A take with this label started this second. Try again in a moment.")
        self.directory = Path(tempfile.mkdtemp(dir=dataset.root, prefix=".capture-"))
        self.files = []
        try:
            for sensor in SENSORS:
                self.files.append((self.directory / sensor).open("xb"))
        except OSError:
            for handle in self.files:
                handle.close()
            shutil.rmtree(self.directory)
            raise
        self.counts = [0, 0]
        self.drops_at_start = drops
        self.packet_crc_errors_at_start = packet_crc_errors or {}
        self.packet_crc_errors = {}
        self.udp_deltas = None
        self.duration_s = None
        self.stopped_at = None
        self.write_failed = False

    def offer(self, sensor, depth, ts_us, frame_id, rx_ns):
        self.files[sensor].write(RECORD_HEADER.pack(ts_us, frame_id, rx_ns) + depth)
        self.counts[sensor] += 1

    def finish(self, drops, packet_crc_errors=None):
        if self.stopped_at is None:
            self.stopped_at = datetime.now().astimezone()
            self.duration_s = (time.monotonic_ns() - self.started_ns) / 1e9
            self.udp_deltas = {
                name: {key: max(0, end.get(key, 0) - start.get(key, 0)) for key in DROP_KEYS}
                for name, start, end in zip(SENSORS, self.drops_at_start, drops)
            }
            self.packet_crc_errors = {
                key: max(0, value - self.packet_crc_errors_at_start.get(key, 0))
                for key, value in (packet_crc_errors or {}).items()
            }
        for handle in self.files:
            if not handle.closed:
                handle.close()

    def save(self, dataset):
        output = self.directory / "output"
        output.mkdir(exist_ok=True)
        values = {}
        for sensor, count in zip(SENSORS, self.counts):
            records = (np.memmap(self.directory / sensor, dtype=RECORD, mode="r", shape=(count,))
                       if count else np.empty(0, dtype=RECORD))
            for field in RECORD.names:
                values[f"{sensor}_{field}"] = records[field]
        np.savez(output / "frames.npz", **values)
        summary = {
            "id": self.id, "person": self.person, "category": self.category,
            "exercise": self.exercise, "notes": self.notes,
            "portrait_view": self.portrait_view, "started_at": self.started_at.isoformat(),
            "stopped_at": self.stopped_at.isoformat(), "duration_s": round(self.duration_s, 6),
            "source": self.source,
            **{f"{sensor}_frames": count for sensor, count in zip(SENSORS, self.counts)},
        }
        qa_summary = summarize_qa(values, self.duration_s, self.udp_deltas,
                                  self.packet_crc_errors, self.write_failed)
        metadata = dict(summary, frame_counts=dict(zip(SENSORS, self.counts)),
                        udp_drop_stats=self.udp_deltas, capture_write_error=self.write_failed,
                        depth_units="mm", invalid_depth_mm=INVALID, depth_shape=list(SHAPE),
                        geometry=self.geometry, qa_summary=qa_summary)
        (output / "metadata.json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
        dataset.publish(output, summary)
        shutil.rmtree(self.directory, ignore_errors=True)
        return dict(summary, qa_summary=qa_summary)


class Capture:
    def __init__(self, dataset, mock, inference=None):
        self.dataset = dataset
        self.source = "mock" if mock else "ethernet"
        self.inference = inference
        self.lock = threading.Lock()
        self.frames = [None, None]
        self.arrivals = [deque(), deque()]
        self.counts = [0, 0]
        self.drops = [dict.fromkeys(DROP_KEYS, 0) for _ in SENSORS]
        self.previous = [dict.fromkeys(DROP_KEYS, 0) for _ in SENSORS]
        self.previous_packet_crc_errors = dict.fromkeys(PACKET_CRC_KEYS, 0)
        self.packet_crc_errors = dict.fromkeys(PACKET_CRC_KEYS, 0)
        self.udp_session = None
        self.source_error = ""
        self.take = None
        self.phase = "idle"

    def frame(self, sensor, depth, ts_us, frame_id, rx_ns):
        pixels = depth.tobytes()
        encoded = base64.b64encode(pixels).decode("ascii")
        valid = int(np.count_nonzero((depth > 0) & (depth < INVALID)))
        with self.lock:
            previous = self.frames[sensor]
            if self.inference is not None:
                if previous and rx_ns - previous["rx_ns"] > 1_000_000_000:
                    self.inference.reset()
                self.inference.push_frame(SENSORS[sensor], depth, ts_us)
            self.counts[sensor] += 1
            self.arrivals[sensor].append(rx_ns)
            self._prune(sensor, rx_ns)
            self.frames[sensor] = dict(depth=encoded, valid=valid, rx_ns=rx_ns, frame_id=frame_id, ts_us=ts_us)
            self.source_error = ""
            if self.phase == "recording":
                try:
                    self.take.offer(sensor, pixels, ts_us, frame_id, rx_ns)
                except OSError:
                    LOG.exception("Unable to write capture frame")
                    self.take.write_failed = True
                    self.phase = "save_error"

    def _prune(self, sensor, now_ns):
        window = self.arrivals[sensor]
        while window and now_ns - window[0] > 1_000_000_000:
            window.popleft()

    def report(self, report):
        with self.lock:
            if report["session"] != self.udp_session:
                self.previous = [dict.fromkeys(DROP_KEYS, 0) for _ in SENSORS]
                self.previous_packet_crc_errors = dict.fromkeys(PACKET_CRC_KEYS, 0)
                self.udp_session = report["session"]
            for key in PACKET_CRC_KEYS:
                if key in report:
                    value = report[key]
                    self.packet_crc_errors[key] += max(0, value - self.previous_packet_crc_errors[key])
                    self.previous_packet_crc_errors[key] = value
            for data in report["sensors"]:
                sensor = data["sensor"]
                board = data.get("board")
                values = {key: data[key] for key in ("expired", "evicted", "conflicts", "frame_crc_errors")}
                values["missing"] = max(0, data["missing"] - data["pending"])
                if board:
                    values.update(queue_dropped=board["queue_dropped"], sensor_missing=board["sensor_missing"])
                for key, value in values.items():
                    self.drops[sensor][key] = max(0, self.drops[sensor][key] + value - self.previous[sensor][key])
                    self.previous[sensor][key] = value

    def start(self, labels):
        with self.lock:
            if self.phase != "idle":
                raise HTTPException(409, "A take is already active or awaiting save.")
            if not any(frame and time.monotonic_ns() - frame["rx_ns"] < 1_000_000_000
                       for frame in self.frames):
                raise HTTPException(409, "Wait for a sensor to begin streaming.")
            self.take = Take(self.dataset, labels, self.source, [item.copy() for item in self.drops],
                             self.packet_crc_errors.copy())
            self.phase = "recording"
            if self.inference is not None:
                self.inference.reset()

    def stop(self):
        with self.lock:
            if self.phase not in ("recording", "save_error"):
                raise HTTPException(409, "There is no take ready to save.")
            take = self.take
            self.phase = "saving"
            if self.inference is not None:
                self.inference.reset()
            drops = [item.copy() for item in self.drops]
            packet_crc_errors = self.packet_crc_errors.copy()
        try:
            take.finish(drops, packet_crc_errors)
            result = take.save(self.dataset)
        except Exception:
            with self.lock:
                self.phase = "save_error"
            raise
        with self.lock:
            self.take = None
            self.phase = "idle"
        return result

    def snapshot(self, last_counts):
        with self.lock:
            now = time.monotonic_ns()
            sensors = []
            for sensor, frame in enumerate(self.frames):
                self._prune(sensor, now)
                arrivals = self.arrivals[sensor]
                connected = bool(arrivals)
                span = arrivals[-1] - arrivals[0] if connected else 0
                fps = (len(arrivals) - 1) * 1e9 / span if span > 0 else 0
                update = dict(id=sensor, count=self.counts[sensor], fps=round(fps, 1),
                              connected=connected, valid=frame["valid"] if frame else 0,
                              **self.drops[sensor])
                if frame and last_counts[sensor] != self.counts[sensor]:
                    update.update(depth=frame["depth"], frame_id=frame["frame_id"], ts_us=frame["ts_us"])
                    last_counts[sensor] = self.counts[sensor]
                sensors.append(update)
            take = self.take
            elapsed = 0
            if take:
                elapsed = take.duration_s if take.duration_s is not None else (now - take.started_ns) / 1e9
            inference = None
            if self.inference is not None:
                inference = self.inference.snapshot(all(sensor["connected"] for sensor in sensors))
            return dict(sensors=sensors, source=self.source, source_error=self.source_error,
                        phase=self.phase, elapsed=elapsed, captured=list(take.counts) if take else [0, 0],
                        inference=inference)


def run_mock(capture, stop):
    y, x = np.mgrid[:SHAPE[0], :SHAPE[1]]
    origin = time.monotonic_ns()
    sequence = 0
    while not stop.is_set():
        sequence += 1
        now = time.monotonic_ns()
        elapsed = (now - origin) / 1e9
        for sensor in range(2):
            center_x = 26 + 9 * np.sin(elapsed * (1.3 + sensor * .3) + sensor * 2)
            center_y = 20 + 6 * np.cos(elapsed * 1.5 + sensor * 2)
            body = ((x - center_x) / 8) ** 2 + ((y - center_y) / 13) ** 2
            distance = 2530 + 320 * np.cos((x + sensor * 4) / 13) + y * 5
            distance -= 1520 * np.exp(-body * 1.65) + 125 * np.exp(-((x - 11) / 5) ** 2)
            distance[(y < 3) | ((x + sensor * 5) % 19 == 0) & (y > 34)] = INVALID
            capture.frame(sensor, np.rint(distance).astype("<u2"), (now - origin) // 1000, sequence, now)
        stop.wait(max(0, .05 - (time.monotonic_ns() - now) / 1e9))


def run_live(capture, stop):
    sys.path.insert(0, str(FIRMWARE))
    from tools.ethernet_dual.protocol import parse_status
    from tools.ethernet_dual.receiver import Receiver
    from tools.ethernet_e3.protocol import ProtocolError

    class LiveReceiver(Receiver):
        status_crc_errors = 0

        def handle(self, wire, peer, now):
            if wire[:5] in (b"VL9D\x03", b"VL9S\x03"):
                status_rejected = self.status_rejected
                super().handle(wire, peer, now)
                if self.status_rejected != status_rejected:
                    try:
                        parse_status(wire, self.session)
                    except ProtocolError as exc:
                        self.status_crc_errors += str(exc) == "status CRC"
                # Sample decoder counters before the next periodic report, even for short takes.
                capture.report({
                    "session": f"{self.session:08x}",
                    "fragment_crc_errors": self.assembler.fragment_crc_errors,
                    "status_crc_errors": self.status_crc_errors,
                    "sensors": [
                        dict(sensor=sensor, missing=stream.missing, pending=len(stream.pending),
                             expired=stream.expired, evicted=stream.evicted, conflicts=stream.conflicts,
                             frame_crc_errors=stream.frame_crc_errors, board=self.status_by_sensor[sensor])
                        for sensor, stream in enumerate(self.assembler.streams)
                    ],
                })

    def on_frame(frame):
        capture.frame(frame.sensor, depth_to_u16(frame.raw),
                      frame.timestamp_us, frame.frame_id, frame.received_ns)

    while not stop.is_set():
        try:
            if capture.inference is not None:
                with capture.lock:
                    capture.inference.reset()
            LiveReceiver(on_frame=on_frame, on_stats=capture.report).run(stop)
        except (OSError, TimeoutError) as exc:
            message = (f"Waiting for Ethernet frames at 192.168.77.1:50000 ({exc}). "
                       "Check the board, Ethernet address, and other receivers.")
            with capture.lock:
                capture.source_error = message
            stop.wait(1.5)


def same_origin(headers):
    origin = headers.get("origin")
    return origin is None or origin == f"http://{headers.get('host')}"


def create_app(dataset_root, mock, inference=None, npu_uart_log=None):
    dataset = Dataset(dataset_root)
    capture = Capture(dataset, mock, inference)
    onboard = NpuLogWatcher(NPU_RUNS, npu_uart_log)

    @asynccontextmanager
    async def lifespan(_app):
        dataset.root.mkdir(parents=True, exist_ok=True)
        stop = threading.Event()

        def source():
            try:
                (run_mock if mock else run_live)(capture, stop)
            except Exception:
                LOG.exception("Depth source failed")
                with capture.lock:
                    capture.source_error = "Depth source failed. See the server log."

        worker = threading.Thread(target=source, name="depth-source")
        uart_worker = threading.Thread(target=onboard.run, args=(stop,), name="npu-uart-log")
        if inference is not None:
            inference.start()
            LOG.info("Live exercise inference uses %s", inference.snapshot(False)["provider"])
        worker.start()
        uart_worker.start()
        try:
            yield
        finally:
            stop.set()
            await asyncio.to_thread(worker.join)
            await asyncio.to_thread(uart_worker.join)
            if capture.phase in ("recording", "save_error"):
                try:
                    await asyncio.to_thread(capture.stop)
                except Exception:
                    LOG.exception("Unable to save take on shutdown. Capture data is in %s", capture.take.directory)
            if inference is not None:
                await asyncio.to_thread(inference.close)

    app = FastAPI(lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)
    app.add_middleware(TrustedHostMiddleware, allowed_hosts=["127.0.0.1", "localhost"])

    @app.middleware("http")
    async def reject_cross_origin(request: Request, call_next):
        if request.method == "POST" and not same_origin(request.headers):
            return JSONResponse({"detail": "Use the capture app from its local address."}, status_code=403)
        return await call_next(request)

    @app.get("/")
    def index():
        template = (APP_DIR / "static" / "index.html").read_text(encoding="utf-8")
        page = template.replace("<!-- exercise groups -->", exercise_options(), 1)
        page = page.replace("<!-- capture geometry -->", json.dumps(GEOMETRY), 1)
        return HTMLResponse(page, headers={"Cache-Control": "no-store"})

    @app.get("/api/sessions")
    def sessions():
        return dataset.recent()

    @app.post("/api/record/start")
    def start(labels: Labels):
        try:
            capture.start(labels)
        except OSError as exc:
            LOG.exception("Unable to start capture")
            raise HTTPException(500, "Could not create a take. Check the dataset directory.") from exc
        return {"phase": "recording"}

    @app.post("/api/record/stop")
    def stop_recording():
        try:
            return capture.stop()
        except OSError as exc:
            LOG.exception("Unable to save take")
            raise HTTPException(500, "Could not save the take. Check disk space and retry Stop.") from exc

    @app.post("/api/sessions/delete")
    def delete(session: SessionID):
        try:
            dataset.delete(session.id)
        except OSError as exc:
            LOG.exception("Unable to delete take")
            raise HTTPException(500, "Could not delete the take. Check the dataset directory.") from exc
        return {"id": session.id}

    @app.websocket("/ws")
    async def updates(socket: WebSocket):
        if not same_origin(socket.headers):
            await socket.close(code=1008)
            return
        await socket.accept()
        counts = [-1, -1]
        try:
            while True:
                state = capture.snapshot(counts)
                board = onboard.snapshot()
                if prediction := board["prediction"]:
                    category = CATEGORY_BY_EXERCISE.get(prediction["class_name"])
                    board["mode"] = "hold" if category == "static_holds" else "reps"
                state["onboard_npu"] = board
                await socket.send_json(state)
                await asyncio.sleep(.05)
        except (WebSocketDisconnect, OSError):
            pass

    return app


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mock", action="store_true", help="Generate two synthetic streams at 20 FPS.")
    parser.add_argument("--port", type=int, default=8000, help="Local HTTP port (default: 8000).")
    parser.add_argument("--dataset-root", type=Path, default=DATASETS, help="Override datasets directory.")
    parser.add_argument("--inference", action="store_true", help="Enable live exercise predictions.")
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST, help="Window dataset manifest.")
    parser.add_argument("--model", type=Path, default=DEFAULT_MODEL, help="Static ONNX model with float32 input.")
    parser.add_argument("--provider", choices=("auto", "cpu", "cuda"), default="auto",
                        help="ONNX Runtime provider preference. CUDA requests can fall back to CPU.")
    parser.add_argument("--npu-uart-log", type=Path,
                        default=os.environ.get("NPU_UART_LOG") or os.environ.get("CAPTURE_NPU_UART_LOG") or None,
                        help="Follow a UART log for on-board predictions and reps. Defaults to the newest Stage 2 run.")
    args = parser.parse_args()
    inference = None
    if args.inference:
        if not __package__:
            sys.path.insert(0, str(APP_DIR.parent))
        from capture_web.live_inference import LiveInference
        from preprocessing.onnx_classifier import OnnxClassifier
        from preprocessing.realtime import RealtimeWindowBuffer

        try:
            classifier = OnnxClassifier(args.model, args.manifest, args.provider)
            buffer = RealtimeWindowBuffer.from_manifest(args.manifest, motion_stride=classifier.motion_stride)
            inference = LiveInference(buffer, classifier)
        except Exception as exc:
            parser.error(f"could not enable live exercise inference: {exc}")
    uvicorn.run(create_app(args.dataset_root, args.mock, inference, args.npu_uart_log),
                host="127.0.0.1", port=args.port)


if __name__ == "__main__":
    main()
