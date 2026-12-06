"""Compare actual firmware stream/queue code against the host wire implementation."""
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
import zlib

from tools.ethernet_e3.protocol import Assembler, control, status

ROOT = Path(__file__).resolve().parents[2]
SOURCE = r'''
#include "e3_wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
int main(void) {
    static e3_queue_t queue;
    uint32_t invalid_payload = 0x7fc01234;
    float samples[DEPTH_PIXELS] = {0};
    memcpy(samples, &invalid_payload, sizeof invalid_payload);
    assert(e3_offer(&queue, samples, 41, 89000));
    samples[0] = 432;
    assert(e3_offer(&queue, samples, 42, 120000));
    samples[0] = 654;
    assert(!e3_offer(&queue, samples, 43, 150000));
    assert(queue.high_water == 2 && queue.dropped == 1 && queue.count == 2);
    e3_frame_t *frame = e3_front(&queue);
    assert(frame->frame_id == 41 && frame->timestamp_us == 89000);
    assert(memcmp(frame->samples, &invalid_payload, sizeof invalid_payload) == 0);
    assert(e3_crc32("123456789", 9) == 0xcbf43926);
    frame->crc = e3_crc32(frame->samples, DEPTH_FRAME_BYTES);
    uint8_t out[1264];
    for (unsigned i = 0; i < 8; i++) {
        size_t bytes = e3_fragment(frame, 99, 6, i, out);
        assert(bytes == (i == 7 ? 736 : 1264));
        assert(fwrite(out, 1, bytes, stdout) == bytes);
    }
    e3_pop(&queue);
    assert(e3_offer(&queue, samples, 44, 180000));
    assert(e3_front(&queue)->frame_id == 42);
    e3_pop(&queue);
    assert(e3_front(&queue)->frame_id == 44);
    e3_pop(&queue);
    assert(e3_front(&queue) == NULL);
    uint8_t cmd[24]; uint32_t session; unsigned kind;
    assert(fread(cmd, 1, 24, stdin) == 24);
    assert(e3_control(cmd, &session, &kind) && session == 99 && kind == 1);
    assert(fread(cmd, 1, 24, stdin) == 24);
    assert(e3_control(cmd, &session, &kind) && session == 99 && kind == 3);
    cmd[21] ^= 1;
    assert(!e3_control(cmd, &session, &kind));
    uint32_t fields[E3_STATUS_FIELDS];
    for (unsigned i = 0; i < E3_STATUS_FIELDS; ++i) fields[i] = i + 123U;
    e3_status(out, 99, true, fields);
    assert(fwrite(out, 1, E3_STATUS_BYTES, stdout) == E3_STATUS_BYTES);
}
'''


class FirmwareTests(unittest.TestCase):
    def test_firmware_queue_wire_and_status(self):
        e3 = ROOT/'platform/FSBL/eth_e3'
        with tempfile.TemporaryDirectory() as temp:
            temp = Path(temp)
            (temp/'fixture.c').write_text(SOURCE)
            subprocess.run(['gcc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
                            '-fno-pie', '-no-pie', '-fsanitize=address,undefined',
                            '-fno-sanitize-recover=all', '-I'+str(e3/'Inc'),
                            '-I'+str(ROOT/'platform/FSBL/eth_e2/Inc'),
                            str(temp/'fixture.c'), str(e3/'Src/e3_wire.c'),
                            '-o', str(temp/'test')], check=True)
            import os
            data = subprocess.run([temp/'test'], input=control(99, 1)+control(99, 3),
                                  capture_output=True, check=True,
                                  env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0')).stdout
        a = Assembler(99)
        offset = 0
        for length in [1264]*7+[736]:
            frame = a.feed(data[offset:offset+length], 1)
            offset += length
        self.assertEqual(frame.frame_id, 41)
        self.assertEqual(frame.timestamp_us, 89000)
        self.assertEqual(frame.raw, struct.pack('<I', 0x7fc01234)+bytes(9068))
        self.assertEqual(frame.crc, zlib.crc32(frame.raw))
        self.assertEqual(a.missing, 5)
        report = status(data[offset:], 99)
        self.assertTrue(report['final'])
        self.assertEqual(report['uptime_ms'], 123)
        self.assertEqual(report['abandoned'], 142)
