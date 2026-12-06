import os
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
import zlib

from test_dual import SESSION, emit, packets
from tools.ethernet_dual.protocol import DualAssembler, STATUS, parse_status
from tools.ethernet_dual.receiver import Receiver
from tools.ethernet_e3.protocol import control

ROOT = Path(__file__).resolve().parents[2]
FSBL = ROOT / 'platform/FSBL'
BUILD = FSBL / 'ranging_multi_i3c_cn6_arduino_eth_vis'
C_FIXTURE = r"""
#include "eth_dual.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    e3_queue_t queues[2] = {0};
    float samples[DEPTH_PIXELS] = {0};
    for (unsigned id = 0; id < 2; ++id) {
        uint32_t word = 0x7fc01234U + id;
        memcpy(samples, &word, sizeof word);
        assert(e3_offer(&queues[id], samples, id+100, id*2000+20000));
        if (id == 0) {
            assert(e3_offer(&queues[id], samples, 110, 40000));
            assert(!e3_offer(&queues[id], samples, 111, 41000));
        }
    }
    memset(samples, 0, sizeof samples); /* Invalidate the caller's transform storage. */
    for (unsigned id = 0; id < 2; ++id) {
        e3_frame_t *frame = e3_front(&queues[id]);
        frame->crc = e3_crc32(frame->samples, DEPTH_FRAME_BYTES);
    }
    uint8_t out[DEPTH_HEADER_BYTES+DEPTH_FRAGMENT_BYTES];
    for (unsigned i = 0; i < 8; ++i) {
        for (unsigned id = 0; id < 2; ++id) {
            size_t n = dual_fragment(e3_front(&queues[id]), id, 17, 1, i, out);
            assert(n == (i == 7 ? 736 : 1264));
            assert(fwrite(out, 1, n, stdout) == n);
        }
    }
    for (unsigned id = 0; id < 2; ++id) {
        e3_pop(&queues[id]);
        uint32_t fields[E3_STATUS_FIELDS] = {0};
        fields[4] = queues[id].dropped;
        fields[6] = 1;
        dual_status(out, id, 17, true, fields);
        assert(fwrite(out, 1, DUAL_STATUS_BYTES, stdout) == DUAL_STATUS_BYTES);
    }
    uint8_t cmd[24]; uint32_t nonce; unsigned kind;
    assert(fread(cmd, 1, 24, stdin) == 24);
    assert(e3_control(cmd, &nonce, &kind) && nonce == 17 && kind == 1);
    assert(fread(cmd, 1, 24, stdin) == 24);
    assert(e3_control(cmd, &nonce, &kind) && nonce == 17 && kind == 3);
    assert(queues[0].count == 1 && queues[1].count == 0);
}
"""


class IntegrationTests(unittest.TestCase):
    def test_frame_ack_retries_only_the_failed_transfer(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / 'ack_retry'
            subprocess.run(['gcc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I' + str(BUILD),
                            Path(__file__).with_name('test_ack_retry.c'), '-o', binary], check=True)
            result = subprocess.run([binary], capture_output=True, text=True, check=True)
        self.assertEqual(result.stdout.splitlines(), [
            '[DUAL RETRY] id=1 stage=ack_sensor_frame attempt=1 SER=0x00000100',
            '[DUAL RETRY] id=1 stage=ack_sensor_frame attempt=1 SER=0x00000100',
            '[DUAL RETRY] id=1 stage=ack_sensor_frame attempt=1 SER=0x00000000',
        ])

    def test_actual_firmware_wire_and_snapshot_ownership(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            wire, fixture, binary = (tmp / name for name in ('wire.c', 'fixture.c', 'test'))
            fixture.write_text(C_FIXTURE)
            subprocess.run(['python3', '-B', BUILD / 'overlay.py', 'wire', wire], check=True)
            subprocess.run(['gcc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-fno-pie',
                            '-no-pie', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                            '-I' + str(BUILD), '-I' + str(FSBL/'eth_e3/Inc'), '-I' + str(FSBL/'eth_e2/Inc'),
                            fixture, wire, '-o', binary], check=True)
            data = subprocess.run([binary], input=control(SESSION, 1) + control(SESSION, 3),
                                  capture_output=True, check=True,
                                  env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0')).stdout
        a, offset = DualAssembler(SESSION), 0
        for size in [1264]*14 + [736]*2:
            frame = a.feed(data[offset:offset+size], 1)
            if frame:
                self.assertEqual(frame.raw, struct.pack('<I', 0x7fc01234 + frame.sensor) + bytes(9068))
                self.assertEqual(frame.frame_id, frame.sensor + 100)
                self.assertEqual(frame.timestamp_us, frame.sensor*2000 + 20000)
            offset += size
        self.assertEqual([stream.complete for stream in a.streams], [1, 1])
        for id in range(2):
            sensor, stats = parse_status(data[offset:offset+100], SESSION)
            self.assertEqual((sensor, stats['sent'], stats['queue_dropped'], stats['final']),
                             (id, 1, 1-id, True))
            offset += 100
        self.assertEqual(offset, len(data))

    def test_receiver_reports_absent_stream_without_inheriting_other_counts(self):
        receiver = Receiver()
        peer = receiver.board
        receiver.assembler = DualAssembler(SESSION)
        for wire in packets(1):
            receiver.handle(wire, ('0.0.0.0', 9000), 1)
            receiver.handle(wire, peer, 1)
        report = receiver.report(3)
        self.assertEqual(report['wrong_peer'], 8)
        self.assertEqual(report['sensors'][0]['complete'], 0)
        self.assertIsNone(report['sensors'][0]['age_s'])
        self.assertEqual(report['sensors'][1]['complete'], 1)
        self.assertEqual(report['sensors'][1]['age_s'], 2)

    def test_dual_start_stop_local_udp(self):
        try:
            board = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        except PermissionError:
            self.skipTest('localhost UDP sockets are sandboxed')
        with board:
            try:
                board.bind(('127.0.0.1', 0))
            except PermissionError:
                self.skipTest('localhost UDP bind is sandboxed')
            board.settimeout(4)
            frames, reports, errors = [], [], []
            receiver = Receiver(('127.0.0.1', 0), board.getsockname(), frames.append, reports.append)

            def listen():
                try:
                    receiver.run(threading.Event(), duration=.1, startup_timeout=3)
                except Exception as exc:
                    errors.append(exc)

            worker = threading.Thread(target=listen)
            worker.start()
            try:
                start, peer = board.recvfrom(100)
                nonce = int.from_bytes(start[8:12], 'big')
                self.assertEqual(start, control(nonce, 1))
                self.assertEqual(nonce, receiver.session)
                for group in zip(packets(0, session=nonce), packets(1, session=nonce)):
                    for wire in group:
                        board.sendto(wire, peer)
                stop, sender = board.recvfrom(100)
                self.assertEqual((stop, sender), (control(nonce, 3), peer))
                for sensor in (1, 0):
                    fields = [0] * 20
                    fields[6] = 1
                    status = STATUS.pack(b'VL9S', 3, 2, STATUS.size, nonce, *fields, sensor, 0)
                    board.sendto(status[:-4] + struct.pack('!I', zlib.crc32(status)), peer)
            finally:
                worker.join(5)
            self.assertFalse(worker.is_alive())
            self.assertEqual(errors, [])
            self.assertEqual([f.sensor for f in frames], [0, 1])
            self.assertTrue(reports[-1]['final_board_status'])
            self.assertEqual([s['missing'] for s in reports[-1]['sensors']], [0, 0])

    def test_qt_left_right_and_unique_paint(self):
        os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')
        from PyQt5.QtWidgets import QApplication
        from tools.ethernet_dual.viewer import Viewer
        app = QApplication.instance() or QApplication([])
        viewer = Viewer(('127.0.0.1', 10000), ('127.0.0.1', 10001))
        viewer.timer.stop()
        a = DualAssembler(SESSION)
        for sensor in (1, 0):
            frame = emit(a, packets(sensor), time.monotonic())[0]
            viewer.accept_frame(frame)
        viewer.tick()
        self.assertEqual([m.presentations for m in viewer.metrics], [0, 0])
        self.assertIn('Sensor B', viewer.captions[0].text())
        self.assertIn('Sensor A', viewer.captions[1].text())
        self.assertEqual([v.frame.sensor for v in viewer.views], [0, 1])
        viewer.show()
        app.processEvents()
        self.assertEqual([m.presentations for m in viewer.metrics], [1, 1])
        for view in viewer.views:
            view.repaint()
        self.assertEqual([m.presentations for m in viewer.metrics], [1, 1])
        viewer.close()
