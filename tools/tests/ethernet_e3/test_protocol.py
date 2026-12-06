import struct
import unittest
import zlib

from tools.ethernet_e3.protocol import Assembler, parse_fragment, FRAME_BYTES, ProtocolError


def fragments(seq, frame=None, session=9, raw=None):
    raw = bytes(FRAME_BYTES) if raw is None else raw
    for idx in range(8):
        offset = idx * 1200
        body = raw[offset:offset + 1200]
        wire = bytearray(struct.pack('!4sBBHHHIIQHHHHIHBBIII2I',
            b'VL9D', 2, 1, 3, 64, 0, session, frame or seq, seq * 33000,
            54, 42, idx, 8, offset, len(body), 1, 0, FRAME_BYTES,
            zlib.crc32(raw), 0, seq, 0) + body)
        struct.pack_into('!I', wire, 52, zlib.crc32(wire))
        yield bytes(wire)


class StreamTests(unittest.TestCase):
    def test_reorder_duplicate_and_original_bits(self):
        raw = struct.pack('<I', 0x7fc01234) + bytes(FRAME_BYTES - 4)
        parts = list(fragments(1, raw=raw))
        a = Assembler(9)
        self.assertIsNone(a.feed(parts[7], 0))
        self.assertIsNone(a.feed(parts[7], .01))
        self.assertEqual(a.duplicates, 1)
        for part in reversed(parts[:-2]):
            self.assertIsNone(a.feed(part, .02))
        self.assertEqual(a.feed(parts[6], .03).raw, raw)
        self.assertIsNone(a.feed(parts[0], .04))
        self.assertEqual(a.duplicates, 2)
        for part in parts[1:]:
            self.assertIsNone(a.feed(part, .05))
        self.assertEqual(a.duplicate_frames, 1)

    def test_reordering_frames_and_missing(self):
        a = Assembler(9)
        for seq in [3, 1]:
            for packet in fragments(seq):
                a.feed(packet, 0)
        self.assertEqual(a.missing, 1)
        self.assertEqual(a.out_of_order, 1)

    def test_expiry_and_bounded_slots(self):
        a = Assembler(9, timeout=.25, slots=3)
        for seq in range(1, 10):
            a.feed(next(fragments(seq)), seq / 100)
        self.assertEqual(len(a.pending), 3)
        self.assertEqual(a.evicted, 6)
        a.expire(1)
        self.assertEqual(a.expired, 3)
        self.assertFalse(a.pending)
        self.assertIsNone(a.feed(next(fragments(9)), 1.01))

    def test_crc_and_fragment_geometry(self):
        wire = bytearray(next(fragments(1)))
        wire[-1] ^= 1
        with self.assertRaises(ProtocolError):
            parse_fragment(wire)
        with self.assertRaises(ProtocolError):
            parse_fragment(wire[:-1])

    def test_identity_conflict_and_frame_crc(self):
        a = Assembler(9)
        a.feed(next(fragments(1)), 0)
        a.feed(next(fragments(1, frame=9)), 0)
        self.assertEqual(a.conflicts, 1)
        a = Assembler(9)
        for wire in fragments(1):
            wire = bytearray(wire)
            struct.pack_into('!II', wire, 48, 123, 0)
            struct.pack_into('!I', wire, 52, zlib.crc32(wire))
            a.feed(wire, 0)
        self.assertEqual(a.frame_crc_errors, 1)
        self.assertEqual(a.missing, 1)

    def test_packet_window_does_not_grow(self):
        a = Assembler(9)
        for seq in range(1, 300):
            for wire in fragments(seq):
                a.feed(wire, seq/30)
        self.assertEqual(a.missing, 0)
        self.assertLessEqual(len(a.retired), a.window)
        self.assertEqual(a.complete, 299)
