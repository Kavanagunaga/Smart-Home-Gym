import struct
import tempfile
import unittest
import zlib
from pathlib import Path

from tools.ethernet_e3 import protocol as e3
from tools.ethernet_dual.protocol import DualAssembler, parse_status

SESSION = 17
RAW = (struct.pack('<IIII', 0x7fc01234, 0x80000000, 0x463b8000, 0x7f800000)
       * 567)
OTHER = struct.pack('<f', 600.5) * 2268


def packets(sensor, seq=1, *, frame=100, us=100000, raw=RAW, version=3, crc=None, session=SESSION):
    result = []
    for idx in range(8):
        offset = idx * 1200
        body = raw[offset:offset+1200]
        wire = e3.HEADER.pack(b'VL9D', version, 1, 3, 64, sensor, session,
                              frame, us, 54, 42, idx, 8, offset, len(body), 1, 0,
                              len(raw), zlib.crc32(raw) if crc is None else crc,
                              0, seq, 0) + body
        result.append(wire[:52] + struct.pack('!I', zlib.crc32(wire)) + wire[56:])
    return result


def emit(assembler, wires, now=1):
    return [frame for wire in wires if (frame := assembler.feed(wire, now)) is not None]


class ReassemblyTests(unittest.TestCase):
    def test_interleaved_same_sequence(self):
        a = DualAssembler(SESSION)
        wires = [p for pair in zip(packets(0), packets(1, raw=OTHER)) for p in pair]
        frames = emit(a, wires)
        self.assertEqual([(f.sensor, f.sequence, f.raw) for f in frames],
                         [(0, 1, RAW), (1, 1, OTHER)])
        self.assertEqual(emit(a, wires), [])

    def test_loss_reordering_and_retirement(self):
        a = DualAssembler(SESSION, timeout=.25)
        b = packets(0)
        self.assertEqual(emit(a, b[:7]), [])
        self.assertEqual(emit(a, list(reversed(packets(1))))[0].sensor, 1)
        a.expire(1.3)
        self.assertEqual(emit(a, b[7:], 1.4), [])
        self.assertEqual(a.streams[0].missing, 1)
        self.assertEqual(a.streams[1].missing, 0)
        self.assertEqual(emit(a, list(reversed(packets(0, 2))), 1.5)[0].sensor, 0)

    def test_crc_covers_sensor_and_samples(self):
        a = DualAssembler(SESSION)
        bad = bytearray(packets(0)[0])
        bad[11] ^= 1
        self.assertIsNone(a.feed(bad, 1))
        bad = bytearray(packets(0)[0])
        bad[-1] ^= 1
        self.assertIsNone(a.feed(bad, 1))
        self.assertEqual(emit(a, packets(0, crc=123)), [])
        self.assertEqual(a.fragment_crc_errors, 2)
        self.assertEqual(a.streams[0].frame_crc_errors, 1)
        self.assertEqual(emit(a, packets(1))[0].raw, RAW)

    def test_single_sensor_streams(self):
        for sensor in (0, 1):
            with self.subTest(sensor=sensor):
                a = DualAssembler(SESSION)
                self.assertEqual(emit(a, packets(sensor))[0].sensor, sensor)
                self.assertEqual(a.streams[1-sensor].complete, 0)

    def test_session_and_bounded_state(self):
        a = DualAssembler(SESSION, timeout=.25, slots=2, window=6)
        for seq in range(1, 20):
            a.feed(packets(0, seq)[0], 1)
        self.assertLessEqual(len(a.streams[0].pending), 2)
        self.assertLessEqual(len(a.streams[0].retired), 6)
        self.assertEqual(len(a.streams[1].pending), 0)
        wrong = DualAssembler(SESSION+1)
        self.assertEqual(emit(wrong, packets(1)), [])

    def test_legacy_single_sensor_e3(self):
        wires = packets(0, version=2)
        self.assertEqual(emit(e3.Assembler(SESSION), wires)[0].raw, RAW)
        self.assertEqual(emit(DualAssembler(SESSION), wires)[0].sensor, 1)
        fields = [0] * len(e3.STATUS_NAMES)
        body = e3.STATUS.pack(b'VL9S', 2, 2, e3.STATUS.size, SESSION, *fields, 0)
        legacy = body[:-4] + struct.pack('!I', zlib.crc32(body))
        sensor, stats = parse_status(legacy, SESSION)
        self.assertEqual(sensor, 1)
        self.assertTrue(stats['final'])

    def test_dual_status_validates_sensor_and_crc(self):
        fields = [0] * len(e3.STATUS_NAMES)
        fields[e3.STATUS_NAMES.index('sent')] = 52
        body = struct.pack('!4sBBH23I', b'VL9S', 3, 2, 100, SESSION, *fields, 0, 0)
        wire = body[:-4] + struct.pack('!I', zlib.crc32(body))
        sensor, stats = parse_status(wire, SESSION)
        self.assertEqual((sensor, stats['sent'], stats['final']), (0, 52, True))
        with self.assertRaises(e3.ProtocolError):
            parse_status(wire[:-5] + bytes([1]) + wire[-4:], SESSION)


class DisplayTests(unittest.TestCase):
    def test_board_fps_independent_from_arrival_and_presentations(self):
        from tools.ethernet_dual.model import SensorMetrics
        a = DualAssembler(SESSION)
        states = [SensorMetrics(), SensorMetrics()]
        for n in range(1, 5):
            for sensor, interval in enumerate((40000, 50000)):
                frame = emit(a, packets(sensor, n, frame=100+n, us=n*interval), 1+n*.1)[0]
                state = states[sensor]
                state.observe(frame)
                if sensor == 0 and n in (2, 4):
                    state.present(frame, 1+n*.1)
                    state.present(frame, 1+n*.1)  # repaint of the same data
        self.assertAlmostEqual(states[0].acquisition_fps(1.41), 25)
        self.assertAlmostEqual(states[1].acquisition_fps(1.41), 20)
        self.assertAlmostEqual(states[0].displayed_fps(1.41), 5)
        self.assertEqual(states[1].displayed_fps(1.41), 0)

    def test_frozen_sensor_age_and_reordering(self):
        from tools.ethernet_dual.model import SensorMetrics
        a = DualAssembler(SESSION)
        states = [SensorMetrics(), SensorMetrics()]
        for sensor, seqs in enumerate(((1, 3, 2), (1, 2, 3, 4))):
            for n in seqs:
                received = 1.0 if sensor == 0 else 3.0 + n*.05
                states[sensor].observe(emit(a, packets(sensor,n,frame=n,us=n*40000),received)[0])
        self.assertEqual(states[0].latest.frame_id, 3)
        self.assertEqual(states[0].received, 3)
        self.assertAlmostEqual(states[0].age(3.21), 2.21)
        self.assertEqual(states[0].acquisition_fps(3.21), 0)
        self.assertAlmostEqual(states[1].acquisition_fps(3.21), 25)

    def test_fixed_positions(self):
        from tools.ethernet_dual.model import SENSOR_PANELS
        self.assertEqual(SENSOR_PANELS, ((0, 'Sensor B · CN6 · I3C2'), (1, 'Sensor A · Arduino · I3C1')))

    def test_recording_preserves_original_samples(self):
        from tools.ethernet_dual.recording import DualRecorder, playback
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp) / 'recording'
            recording = DualRecorder(directory)
            a = DualAssembler(SESSION)
            for sensor, data in enumerate((RAW, OTHER)):
                recording.offer(emit(a, packets(sensor, raw=data), 1+sensor)[0])
            recording.close()
            frames = list(playback(directory))
            self.assertEqual([(f.sensor, f.sequence, f.raw) for f in frames],
                             [(0, 1, RAW), (1, 1, OTHER)])


if __name__ == '__main__':
    unittest.main()
