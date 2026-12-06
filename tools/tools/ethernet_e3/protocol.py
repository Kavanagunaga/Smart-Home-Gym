"""E3 continuous wire protocol. Integers are big endian, ZF32 payload is little endian."""
from dataclasses import dataclass
import struct
import zlib

WIDTH, HEIGHT, FRAME_BYTES = 54, 42, 9072
FRAG_BYTES, FRAGMENTS = 1200, 8
HEADER = struct.Struct('!4sBBHHHIIQHHHHIHBBIII2I')
CONTROL = struct.Struct('!4sBBHIIII')
STATUS_NAMES = (
    'uptime_ms', 'captured', 'sensor_missing', 'processed', 'queue_dropped',
    'submitted', 'sent', 'udp_bytes', 'queue_high_water', 'service_max_us',
    'gap_max_us', 'service_us_total', 'transform_max_us', 'hal', 'dma', 'mac',
    'tx_backpressure', 'rx_pool_empty', 'irq_errors', 'abandoned',
)
STATUS = struct.Struct(f'!4sBBH{len(STATUS_NAMES) + 2}I')


class ProtocolError(ValueError):
    pass


@dataclass(frozen=True)
class Frame:
    session: int
    sequence: int
    frame_id: int
    timestamp_us: int
    crc: int
    raw: bytes
    received_ns: int


def parse_fragment(wire):
    if len(wire) < HEADER.size:
        raise ProtocolError('short header')
    (magic, version, fmt, flags, header, sensor, session, frame, stamp,
     width, height, index, count, offset, size, unit, reserved, total,
     crc, packet_crc, seq, extension) = HEADER.unpack_from(wire)
    if (magic, version, fmt, flags, header, sensor, width, height, count, unit,
        reserved, total, extension) != (b'VL9D', 2, 1, 3, 64, 0, WIDTH, HEIGHT,
                                         FRAGMENTS, 1, 0, FRAME_BYTES, 0):
        raise ProtocolError('unsupported fragment header')
    if (not session or not seq or stamp % 1000 or index >= FRAGMENTS or
        offset != index * FRAG_BYTES or size != min(FRAG_BYTES, FRAME_BYTES - offset) or
        len(wire) != header + size):
        raise ProtocolError('invalid fragment geometry')
    if zlib.crc32(wire[:52] + bytes(4) + wire[56:]) != packet_crc:
        raise ProtocolError('fragment CRC')
    return (session, seq, frame, stamp, crc), index, bytes(wire[64:])


def control(session, kind):
    wire = CONTROL.pack(b'VL9C', 2, kind, 24, session, 0, 0, 0)
    return wire[:20] + struct.pack('!I', zlib.crc32(wire))


def status(wire, session):
    if len(wire) != STATUS.size:
        raise ProtocolError('status length')
    magic, version, kind, size, identity, *fields = STATUS.unpack(wire)
    if (magic, version, kind, size, identity) not in ((b'VL9S', 2, 1, STATUS.size, session), (b'VL9S', 2, 2, STATUS.size, session)):
        raise ProtocolError('status header/session')
    if zlib.crc32(wire[:-4] + bytes(4)) != fields[-1]:
        raise ProtocolError('status CRC')
    return dict(zip(STATUS_NAMES, fields[:-1]), final=kind == 2)


class Assembler:
    """Fixed-size packet assemblies and terminal sequence history.

    Missing is provisional until the receive window drains. Every emitted
    sequence is unique. Expired, evicted or conflicting frames stay retired.
    """
    def __init__(self, session, timeout=.25, slots=8, window=64):
        if not session or timeout <= 0 or not 0 < slots <= window:
            raise ValueError('invalid assembly limits')
        self.session, self.timeout, self.slots, self.window = session, timeout, slots, window
        self.pending, self.retired = {}, {}
        self.highest = self.highest_complete = self.board_sent = 0
        self.complete = self.duplicates = self.out_of_order = self.late = 0
        self.duplicate_frames = 0
        self.expired = self.evicted = self.conflicts = self.frame_crc_errors = 0
        self.fragment_crc_errors = self.rejected = 0

    @property
    def missing(self):
        return max(self.highest, self.board_sent) - self.complete

    def expire(self, now):
        for seq, (_, first, _) in tuple(self.pending.items()):
            if now - first >= self.timeout:
                self.pending.pop(seq)
                self.retired[seq] = None
                self.expired += 1

    def feed(self, wire, now):
        self.expire(now)
        try:
            identity, index, body = parse_fragment(wire)
            if identity[0] != self.session:
                raise ProtocolError('wrong session')
        except ProtocolError as exc:
            self.rejected += 1
            self.fragment_crc_errors += str(exc) == 'fragment CRC'
            return None
        seq = identity[1]
        if seq <= self.highest - self.window:
            self.late += 1
            return None
        if seq > self.highest:
            self.highest = seq
            for old in tuple(self.retired):
                if old <= seq - self.window:
                    del self.retired[old]
            for old in tuple(self.pending):
                if old <= seq - self.window:
                    del self.pending[old]
                    self.evicted += 1
        if seq in self.retired:
            replay = self.retired[seq]
            if replay is not None:
                self.duplicates += 1
                replay |= 1 << index
                if replay == (1 << FRAGMENTS) - 1:
                    self.duplicate_frames += 1
                    replay = 0
                self.retired[seq] = replay
            else:
                self.late += 1
            return None
        if seq not in self.pending:
            if len(self.pending) == self.slots:
                oldest = next(iter(self.pending))
                del self.pending[oldest]
                self.retired[oldest] = None
                self.evicted += 1
            self.pending[seq] = (identity, now, {})
        expected, _, parts = self.pending[seq]
        if identity != expected or (index in parts and parts[index] != body):
            del self.pending[seq]
            self.retired[seq] = None
            self.conflicts += 1
            return None
        if index in parts:
            self.duplicates += 1
            return None
        parts[index] = body
        if len(parts) < FRAGMENTS:
            return None
        raw = b''.join(parts[i] for i in range(FRAGMENTS))
        del self.pending[seq]
        valid = zlib.crc32(raw) == identity[-1]
        self.retired[seq] = 0 if valid else None
        if not valid:
            self.frame_crc_errors += 1
            return None
        self.complete += 1
        self.out_of_order += seq < self.highest_complete
        self.highest_complete = max(self.highest_complete, seq)
        return Frame(*identity, raw, int(now * 1e9))
