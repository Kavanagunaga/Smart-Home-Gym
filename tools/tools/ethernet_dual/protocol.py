"""VL9D/VL9S v3, sharing the E3 v2 control session and packet geometry."""
from dataclasses import dataclass
import struct
import zlib

from tools.ethernet_e3 import protocol as e3

SENSORS = (0, 1)
LEGACY_SENSOR = 1  # The validated E3 single-sensor build uses Arduino/I3C1.
STATUS = struct.Struct('!4sBBH23I')


@dataclass(frozen=True)
class Frame(e3.Frame):
    sensor: int
    version: int


def parse_fragment(wire):
    if len(wire) >= 5 and wire[4] == 2:
        identity, index, body = e3.parse_fragment(wire)
        return LEGACY_SENSOR, 2, identity, index, body
    if len(wire) < e3.HEADER.size:
        raise e3.ProtocolError('short header')
    (magic, version, fmt, flags, header, sensor, session, frame, stamp,
     width, height, index, count, offset, size, unit, reserved, total,
     crc, packet_crc, seq, extension) = e3.HEADER.unpack_from(wire)
    if (magic, version, fmt, flags, header, width, height, count, unit,
        reserved, total, extension) != (b'VL9D', 3, 1, 3, 64, e3.WIDTH, e3.HEIGHT,
                                        e3.FRAGMENTS, 1, 0, e3.FRAME_BYTES, 0) or sensor not in SENSORS:
        raise e3.ProtocolError('unsupported v3 fragment header')
    if (not session or not seq or stamp % 1000 or index >= e3.FRAGMENTS or
        offset != index * e3.FRAG_BYTES or size != min(e3.FRAG_BYTES, total-offset) or
        len(wire) != header + size):
        raise e3.ProtocolError('invalid fragment geometry')
    if zlib.crc32(wire[:52] + bytes(4) + wire[56:]) != packet_crc:
        raise e3.ProtocolError('fragment CRC')
    return sensor, version, (session, seq, frame, stamp, crc), index, bytes(wire[header:])


def parse_status(wire, session):
    if len(wire) >= 5 and wire[4] == 2:
        return LEGACY_SENSOR, e3.status(wire, session)
    if len(wire) != STATUS.size:
        raise e3.ProtocolError('status length')
    magic, version, kind, size, identity, *fields, sensor, crc = STATUS.unpack(wire)
    if ((magic, version, size, identity) != (b'VL9S', 3, STATUS.size, session)
        or kind not in (1, 2) or sensor not in SENSORS):
        raise e3.ProtocolError('status header/session/sensor')
    if zlib.crc32(wire[:-4] + bytes(4)) != crc:
        raise e3.ProtocolError('status CRC')
    return sensor, dict(zip(e3.STATUS_NAMES, fields), final=kind == 2)


class Stream:
    def __init__(self, timeout, slots, window):
        self.timeout, self.slots, self.window = timeout, slots, window
        self.pending, self.retired = {}, set()
        self.highest = self.complete = self.board_sent = 0
        self.expired = self.evicted = self.conflicts = self.duplicates = self.frame_crc_errors = 0

    @property
    def missing(self):
        return max(self.highest, self.board_sent) - self.complete

    def retire(self, seq):
        del self.pending[seq]
        self.retired.add(seq)

    def expire(self, now):
        for seq, (_, start, _) in tuple(self.pending.items()):
            if now - start >= self.timeout:
                self.retire(seq)
                self.expired += 1

    def feed(self, sensor, version, identity, index, body, now):
        seq = identity[1]
        if seq <= self.highest - self.window or seq in self.retired:
            self.duplicates += 1
            return None
        if seq > self.highest:
            self.highest = seq
            floor = seq - self.window
            self.retired = {old for old in self.retired if old > floor}
            for old in tuple(self.pending):
                if old <= floor:
                    del self.pending[old]
                    self.evicted += 1
        if seq not in self.pending:
            if len(self.pending) == self.slots:
                self.retire(next(iter(self.pending)))
                self.evicted += 1
            self.pending[seq] = identity, now, {}
        expected, _, parts = self.pending[seq]
        if identity != expected or (index in parts and parts[index] != body):
            self.retire(seq)
            self.conflicts += 1
            return None
        if index in parts:
            self.duplicates += 1
            return None
        parts[index] = body
        if len(parts) != e3.FRAGMENTS:
            return None
        raw = b''.join(parts[i] for i in range(e3.FRAGMENTS))
        self.retire(seq)
        if zlib.crc32(raw) != identity[-1]:
            self.frame_crc_errors += 1
            return None
        self.complete += 1
        return Frame(*identity, raw, round(now * 1e9), sensor, version)


class DualAssembler:
    def __init__(self, session, timeout=.25, slots=8, window=64):
        if not session or timeout <= 0 or not 0 < slots <= window:
            raise ValueError('invalid assembly limits')
        self.session = session
        self.streams = tuple(Stream(timeout, slots, window) for _ in SENSORS)
        self.version = None
        self.rejected = self.fragment_crc_errors = 0

    def accept_version(self, version):
        if self.version is None:
            self.version = version
        if version != self.version:
            raise e3.ProtocolError('wire version changed inside session')

    def expire(self, now):
        for stream in self.streams:
            stream.expire(now)

    def feed(self, wire, now):
        self.expire(now)
        try:
            sensor, version, identity, index, body = parse_fragment(wire)
            if identity[0] != self.session:
                raise e3.ProtocolError('wrong session')
            self.accept_version(version)
        except e3.ProtocolError as exc:
            self.rejected += 1
            self.fragment_crc_errors += str(exc) == 'fragment CRC'
            return None
        return self.streams[sensor].feed(sensor, version, identity, index, body, now)
