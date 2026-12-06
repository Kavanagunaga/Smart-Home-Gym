"""Load raw sessions, validate their schema and print recording quality metrics."""

import argparse
from dataclasses import dataclass
from datetime import datetime
import json
import math
from pathlib import Path
from zipfile import BadZipFile

import numpy as np

from .align import Pairs, RAW_SHAPE, StitchGeometry, pair_timestamps, portrait

RAW_SESSIONS = Path(__file__).resolve().parents[1] / "datasets" / "raw_sessions"
INVALID_DEPTH_MM = 12000
SENSORS = ("sensor_a", "sensor_b")
DROP_FIELDS = ("missing", "queue_dropped", "sensor_missing", "frame_crc_errors")
PACKET_CRC_FIELDS = ("fragment_crc_errors", "status_crc_errors")
FRAME_FIELDS = {"depth": 2, "ts_us": 8, "frame_id": 4, "rx_ns": 8}


@dataclass(frozen=True)
class SessionInfo:
    path: Path
    person: str
    exercise: str
    started_at: datetime
    duration_s: float
    source: str
    has_packet_crc: bool
    geometry: StitchGeometry = StitchGeometry()


@dataclass(frozen=True)
class Session:
    info: SessionInfo
    a_depth: np.ndarray
    b_depth: np.ndarray
    pairs: Pairs

    def aligned_depth(self):
        """Return paired portrait A and B arrays, in temporal order."""
        return (portrait(self.a_depth[self.pairs.a_indices]),
                portrait(self.b_depth[self.pairs.b_indices]))


def scan_sessions(root, session_ids=()):
    root = Path(root)
    if not root.is_dir():
        raise ValueError(f"raw session directory does not exist: {root}")
    return [path for path in sorted(root.glob("*/*/*"))
            if path.is_dir() and (not session_ids or path.name in session_ids)
            and all((path / name).is_file() for name in ("frames.npz", "metadata.json"))]


def valid_depth(depth):
    return (depth > 0) & (depth < INVALID_DEPTH_MM)


def _require_zero(label, value):
    if type(value) is not int or value != 0:
        raise ValueError(f"{label} must be a zero counter (got {value!r})")


def _load_metadata(path):
    metadata = json.loads((path / "metadata.json").read_text(encoding="utf-8"))
    if not isinstance(metadata, dict):
        raise ValueError("metadata.json must contain an object")
    if metadata.get("depth_shape") != list(RAW_SHAPE):
        raise ValueError(f"depth_shape must be {list(RAW_SHAPE)}")
    if metadata.get("invalid_depth_mm") != INVALID_DEPTH_MM:
        raise ValueError(f"invalid_depth_mm must be {INVALID_DEPTH_MM}")
    if metadata.get("capture_write_error") is not False:
        raise ValueError("capture_write_error must be false")
    drops = metadata.get("udp_drop_stats")
    if not isinstance(drops, dict):
        raise ValueError("udp_drop_stats is missing or malformed")
    for sensor in SENSORS:
        counters = drops.get(sensor)
        if not isinstance(counters, dict) or not set(DROP_FIELDS).issubset(counters):
            raise ValueError(f"UDP drop counters are missing for {sensor}")
        for key, value in counters.items():
            _require_zero(f"udp_drop_stats.{sensor}.{key}", value)

    qa = metadata.get("qa_summary", {})
    if not isinstance(qa, dict):
        raise ValueError("qa_summary must be an object")
    for key in PACKET_CRC_FIELDS:
        if key in qa:
            _require_zero(f"qa_summary.{key}", qa[key])

    person, exercise = path.parent.parent.name, path.parent.name
    if (metadata.get("person"), metadata.get("exercise")) != (person, exercise):
        raise ValueError("person and exercise must match the session directory")
    duration = metadata.get("duration_s")
    if type(duration) not in (int, float) or not math.isfinite(duration) or duration < 0:
        raise ValueError("duration_s must be a finite nonnegative number")
    try:
        start = datetime.fromisoformat(metadata["started_at"].replace("Z", "+00:00"))
    except (KeyError, AttributeError, TypeError, ValueError) as exc:
        raise ValueError("started_at must be an ISO 8601 timestamp") from exc
    if start.utcoffset() is None:
        raise ValueError("started_at must include a UTC offset")
    geometry = metadata.get("geometry", {})
    if not isinstance(geometry, dict):
        raise ValueError("geometry must be an object")
    stitch_keys = ("overlap_rows_px", "sensor_b_dx_px", "stitch_blend_mode")
    stitch = StitchGeometry(**{key: geometry[key] for key in stitch_keys if key in geometry})
    info = SessionInfo(path, person, exercise, start, float(duration),
                       metadata.get("source", ""), all(key in qa for key in PACKET_CRC_FIELDS), stitch)
    return info, metadata


def load_session(path):
    """Return a validated session with paired indices, or raise ValueError."""
    path = Path(path).resolve()
    try:
        info, metadata = _load_metadata(path)
        archive = np.load(path / "frames.npz", allow_pickle=False)
        if not hasattr(archive, "files"):
            raise ValueError("frames.npz must be an NPZ archive")
        with archive:
            depths, timestamps = [], []
            frame_counts = metadata.get("frame_counts", {})
            if not isinstance(frame_counts, dict):
                raise ValueError("frame_counts must be an object")
            for sensor in SENSORS:
                count = None
                for field, itemsize in FRAME_FIELDS.items():
                    key = f"{sensor}_{field}"
                    if key not in archive:
                        raise ValueError(f"frames.npz is missing {key}")
                    array = archive[key]
                    if array.dtype.kind != "u" or array.dtype.itemsize != itemsize:
                        raise ValueError(f"{key} must be uint{itemsize * 8}")
                    if field == "depth":
                        if array.ndim != 3 or array.shape[1:] != RAW_SHAPE:
                            raise ValueError(f"{key} must have shape (N, {RAW_SHAPE[0]}, {RAW_SHAPE[1]})")
                        count = len(array)
                        depths.append(array)
                    elif array.shape != (count,):
                        raise ValueError(f"{key} must contain one value per depth frame")
                    elif field == "ts_us":
                        timestamps.append(array)
                for recorded in (metadata.get(f"{sensor}_frames", count), frame_counts.get(sensor, count)):
                    if type(recorded) is not int or recorded != count:
                        raise ValueError(f"recorded frame count differs for {sensor}")
    except (OSError, EOFError, BadZipFile) as exc:
        raise ValueError(f"cannot read session data: {exc}") from exc
    pairs = pair_timestamps(*timestamps)
    return Session(info, *depths, pairs)


def session_stats(session):
    skew = session.pairs.skew_us
    return {
        "raw_a": len(session.a_depth), "raw_b": len(session.b_depth), "paired": len(skew),
        "median_skew_ms": float(np.median(skew)) / 1000 if skew.size else None,
        "max_skew_ms": float(skew.max()) / 1000 if skew.size else None,
        "valid_a_pct": 100 * np.count_nonzero(valid_depth(session.a_depth)) / session.a_depth.size
        if session.a_depth.size else None,
        "valid_b_pct": 100 * np.count_nonzero(valid_depth(session.b_depth)) / session.b_depth.size
        if session.b_depth.size else None,
    }


def print_table(rows):
    headers = ("Session", "Class", "Duration (s)", "Raw A / B", "Pairs", "Median / max (ms)",
               "Valid A / B (%)", "Status")
    widths = [max(map(len, column)) for column in zip(headers, *rows)]
    for row in (headers, *rows):
        print("  ".join(cell.ljust(width) for cell, width in zip(row, widths)).rstrip())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--raw-root", type=Path, default=RAW_SESSIONS)
    parser.add_argument("--session", action="append", default=[], help="Exact session ID. Repeat to select multiple.")
    args = parser.parse_args()
    try:
        paths = scan_sessions(args.raw_root, args.session)
    except ValueError as exc:
        parser.exit(1, f"{exc}\n")
    absent = sorted(set(args.session) - {path.name for path in paths})
    if absent:
        parser.exit(1, "Sessions missing or incomplete: " + ", ".join(absent) + "\n")
    if not paths:
        parser.exit(1, "No complete raw sessions found.\n")

    def number(value):
        return "—" if value is None else f"{value:.2f}"

    rows, failures = [], 0
    for path in paths:
        try:
            session = load_session(path)
        except ValueError as exc:
            failures += 1
            rows.append((path.name, path.parent.name, "—", "—", "—", "—", "—", f"FAIL: {exc}"))
            continue
        stats = session_stats(session)
        status = "PASS" if session.info.has_packet_crc else "PASS (legacy CRC fields)"
        if stats["paired"] == 0:
            status = "FAIL: no timestamp pairs within 50 ms"
            failures += 1
        rows.append((path.name, session.info.exercise, number(session.info.duration_s),
                     f"{stats['raw_a']} / {stats['raw_b']}", str(stats["paired"]),
                     f"{number(stats['median_skew_ms'])} / {number(stats['max_skew_ms'])}",
                     f"{number(stats['valid_a_pct'])} / {number(stats['valid_b_pct'])}", status))
    print_table(rows)
    return int(failures > 0)


if __name__ == "__main__":
    raise SystemExit(main())
