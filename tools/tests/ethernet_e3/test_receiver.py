import json
from pathlib import Path
import socket
import struct
import tempfile
import threading
import time
import unittest
import zlib

import numpy as np

from test_protocol import fragments
from tools.ethernet_e3.protocol import Frame, STATUS, STATUS_NAMES
from tools.ethernet_e3.receiver import Receiver, Recorder


def status_packet(session, final=False, **fields):
    wire = STATUS.pack(b'VL9S', 2, 2 if final else 1, STATUS.size, session,
                       *(fields.get(key, 0) for key in STATUS_NAMES), 0)
    return wire[:-4]+struct.pack('!I', zlib.crc32(wire))


class ReceiverTests(unittest.TestCase):
    def test_record_original_bits_and_bounded_backlog(self):
        raw = struct.pack('<III', 0x7fc01234, 0x80000000, 0x7f800000)+bytes(9060)
        with tempfile.TemporaryDirectory() as temp:
            recorder = Recorder(Path(temp)/'depth', capacity=2)
            for seq in range(1, 250):
                recorder.offer(Frame(7, seq, seq+5, 33000*seq, zlib.crc32(raw), raw, 100))
            recorder.close()
            result = recorder.statistics()
            self.assertIsNone(result['recording_error'])
            self.assertEqual(result['recorded']+result['recording_dropped'], 249)
            self.assertLessEqual(result['recording_high_water'], 2)
            records = [json.loads(line) for line in (recorder.directory/'frames.jsonl').read_text().splitlines()]
            self.assertEqual(len(records), result['recorded'])
            for item in records:
                depth = np.load(recorder.directory/item['file'], allow_pickle=False)
                self.assertEqual(depth.tobytes(), raw)
                self.assertEqual(item['timestamp_us'], item['sequence']*33000)

    def test_start_stop_and_final_status_over_local_udp(self):
        receiver = Receiver(bind=('127.0.0.1', 0))
        stop = threading.Event()
        frames = []
        receiver.on_frame = frames.append
        errors = []
        try:
            board_socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        except PermissionError:
            self.skipTest('localhost sockets are blocked in this sandbox')
        with board_socket as board:
            board.bind(('127.0.0.1', 0))
            receiver.board = board.getsockname()
            board.settimeout(3)

            def board_loop():
                try:
                    command, peer = board.recvfrom(64)
                    self.assertEqual(command[:6], b'VL9C\x02\x01')
                    for wire in reversed(list(fragments(1, session=receiver.session))):
                        board.sendto(wire, peer)
                    while True:
                        command, _ = board.recvfrom(64)
                        if command[:6] == b'VL9C\x02\x03':
                            break
                    board.sendto(status_packet(receiver.session, final=True, uptime_ms=600, sent=1), peer)
                except (AssertionError, OSError) as exc:
                    errors.append(exc)

            thread = threading.Thread(target=board_loop)
            thread.start()
            try:
                result = receiver.run(stop, duration=.08, startup_timeout=2)
            finally:
                thread.join()
        self.assertFalse(errors)
        self.assertEqual(len(frames), 1)
        self.assertEqual(result['missing'], 0)
        self.assertTrue(result['final_board_status'])

    def test_30s_saved_and_60s_synthetic_replay(self):
        raw = Path('captures/ethernet_e2/session_e5045f04_frame_0000000001/depth_zf32le.bin').read_bytes()
        for seconds in [30, 60]:
            with self.subTest(seconds=seconds):
                receiver = Receiver()
                ids = []
                receiver.on_frame = lambda frame: ids.append(frame.sequence)
                n = 33*seconds
                receiver.handle(status_packet(receiver.session, uptime_ms=100), receiver.board, 10)
                for seq in range(1, n+1):
                    now = 10+seq/33
                    body = raw
                    if seconds == 60:  # Synthetic moving patch, explicitly not a sensor recording.
                        body = struct.pack('<f', 500+seq % 250)+raw[4:]
                    packets = list(fragments(seq, raw=body, session=receiver.session))
                    if seq % 100 == 0:
                        packets.pop(3)
                    for packet in reversed(packets):
                        receiver.handle(packet, receiver.board, now)
                receiver.assembler.expire(now+.3)
                receiver.handle(status_packet(receiver.session, final=True, uptime_ms=seconds*1000+100,
                    captured=n+4, processed=n+4, sensor_missing=2, queue_dropped=4, submitted=n, sent=n,
                    service_us_total=seconds*100000, udp_bytes=n*9584), receiver.board, now+.3)
                report = receiver.report(now+.3, final=True)
                self.assertEqual(report['missing'], n//100)
                self.assertEqual(report['expired'], n//100)
                self.assertEqual(report['board']['queue_dropped'], 4)
                self.assertEqual(report['board_window']['sensor_gaps'], 2)
                self.assertEqual(report['board_window']['service_cpu_percent'], 10)
                self.assertEqual(len(ids), n-n//100)
                self.assertEqual(report['pending'], 0)
                self.assertLessEqual(len(receiver.assembler.retired), 64)
