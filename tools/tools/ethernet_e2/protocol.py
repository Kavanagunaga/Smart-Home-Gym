"""VL9D v1, E2's single 54x42 frame. Integers: network order; floats: LE.

No socket, image interpolation, or replacement of invalid values occurs here.
"""
from dataclasses import dataclass
import struct
import zlib

HEADER = struct.Struct('!4sBBHHHIIQHHHHIHBBIII8s')
CONTROL = struct.Struct('!4sBBHIIII')
FRAME_BYTES = 9072
WIDTH, HEIGHT = 54, 42
FRAGMENT_BYTES, FRAGMENTS = 1200, 8


class ProtocolError(ValueError):
    pass


class IncompleteFrame(ProtocolError):
    def __init__(self, missing):
        self.missing = missing
        super().__init__(f'incomplete frame: missing fragments {missing}; no image saved')


@dataclass(frozen=True)
class PacketHeader:
    session_id: int
    frame_id: int
    timestamp_us: int
    index: int
    offset: int
    frame_crc: int
    flags: int


@dataclass(frozen=True)
class CompletedFrame:
    session_id: int
    frame_id: int
    timestamp_us: int
    frame_crc: int
    raw: bytes
    peer: tuple
    flags: int = 3


def parse_packet(wire):
    if len(wire) < HEADER.size:
        raise ProtocolError('truncated header')
    (magic,version,fmt,flags,hlen,sensor,session,frame,stamp,w,h,index,count,
     offset,length,unit,reserved,total,frame_crc,packet_crc,tail) = HEADER.unpack_from(wire)
    if (magic,version,fmt,flags,hlen,sensor,w,h,count,unit,reserved,total,tail) != (
            b'VL9D',1,1,3,64,0,54,42,8,1,0,9072,bytes(8)):
        raise ProtocolError('unsupported or malformed E2 header')
    if not session or stamp % 1000 or index >= FRAGMENTS or offset != index*FRAGMENT_BYTES:
        raise ProtocolError('invalid session/timestamp/fragment index or offset')
    expected = min(FRAGMENT_BYTES, FRAME_BYTES-offset)
    if length != expected or len(wire) != hlen+length:
        raise ProtocolError('wrong logical fragment or datagram length')
    zeroed = wire[:52] + bytes(4) + wire[56:]
    if zlib.crc32(zeroed) != packet_crc:
        raise ProtocolError(f'fragment {index} CRC mismatch')
    return PacketHeader(session,frame,stamp,index,offset,frame_crc,flags),wire[64:]


def make_control(session, kind, frame_id=0, frame_crc=0):
    if not 0 < session <= 0xffffffff or kind not in (1,2):
        raise ProtocolError('invalid session/control type')
    if kind == 1 and (frame_id or frame_crc):
        raise ProtocolError('START must have zero frame/CRC')
    wire = CONTROL.pack(b'VL9C',1,kind,24,session,frame_id,frame_crc,0)
    return wire[:20] + struct.pack('!I',zlib.crc32(wire))


def parse_control(wire):
    if len(wire) != CONTROL.size:
        raise ProtocolError('wrong control length')
    magic,version,kind,length,session,frame,crc,check = CONTROL.unpack(wire)
    if (magic,version,length) != (b'VL9C',1,24) or kind not in (1,2) or not session:
        raise ProtocolError('invalid control header')
    if zlib.crc32(wire[:20]+bytes(4)) != check or (kind == 1 and (frame or crc)):
        raise ProtocolError('control CRC or START fields invalid')
    return kind,session,frame,crc


class Reassembler:
    """One bounded E2 assembly. Conflicting content permanently poisons it."""
    def __init__(self, session, timeout=2.0, expected_peer=('192.168.77.2',50001)):
        if not 0 < session <= 0xffffffff or timeout <= 0:
            raise ValueError('invalid session or deadline')
        self.session = session
        self.timeout = timeout
        self.expected_peer = expected_peer
        self.received = set()
        self.duplicates = 0
        self.started = None
        self.identity = None
        self.failed = False
        self.parts = {}

    def expire(self, now):
        if self.started is not None and len(self.received) < FRAGMENTS and now-self.started >= self.timeout:
            self.failed = True
            raise IncompleteFrame([i for i in range(FRAGMENTS) if i not in self.received])

    def poison(self, message):
        self.failed = True
        raise ProtocolError(message)

    def feed(self, wire, peer, now):
        if self.failed:
            raise ProtocolError('assembly already invalidated')
        self.expire(now)
        h,body = parse_packet(wire)
        if peer != self.expected_peer or h.session_id != self.session:
            raise ProtocolError('wrong peer or session')
        identity = (peer,h.session_id,h.frame_id,h.timestamp_us,h.frame_crc,h.flags)
        if self.identity is None:
            self.identity = identity
            self.started = now
        elif identity[:3] != self.identity[:3]:
            raise ProtocolError('different frame identity; never splice frames')
        elif identity != self.identity:
            self.poison('conflicting frame metadata')
        if h.index in self.received:
            if self.parts[h.index] != body:
                self.poison('conflicting duplicate fragment')
            self.duplicates += 1
            return None
        self.parts[h.index] = body
        self.received.add(h.index)
        if len(self.received) != FRAGMENTS:
            return None
        raw = b''.join(self.parts[i] for i in range(FRAGMENTS))
        if len(raw) != FRAME_BYTES or zlib.crc32(raw) != h.frame_crc:
            self.poison('complete frame CRC mismatch')
        return CompletedFrame(h.session_id,h.frame_id,h.timestamp_us,h.frame_crc,raw,peer,h.flags)
