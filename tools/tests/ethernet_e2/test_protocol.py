"""Wire and data tests use labelled synthetic fixtures, never hardware measurements."""
import importlib.util
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/ethernet_e2"))
from protocol import (HEADER, Reassembler, ProtocolError, IncompleteFrame,
                      parse_packet, make_control, parse_control)
from depth_data import (as_depth_array, summarize, valid_mask, save_frame,
                        load_capture, compare_uart, compare_uart_capture)

PEER = ("192.168.77.2", 50001)
SESSION = 0x1234ABCD
FRAME = 0xFFFFFFFE
STAMP = 4294967319000
BITS = [0, 0x80000000, 0x7FC12345, 0x7F800000, 0xFF800000,
        0x463B8000, 0xBF800000, 0x443A8000, 1]


def payload():
    return b"".join(struct.pack("<I", BITS[i % len(BITS)]) for i in range(2268))


def packets(raw=None, frame=FRAME, session=SESSION):
    raw = payload() if raw is None else raw
    result = []
    for i in range(8):
        part = raw[i*1200:(i+1)*1200]
        h = HEADER.pack(b"VL9D", 1, 1, 3, 64, 0, session, frame, STAMP,
                        54, 42, i, 8, i*1200, len(part), 1, 0,
                        9072, zlib.crc32(raw), 0, bytes(8))
        wire = bytearray(h + part)
        struct.pack_into("!I", wire, 52, zlib.crc32(wire))
        result.append(bytes(wire))
    return result


def replace_field(packet, index, value):
    fields = list(HEADER.unpack_from(packet))
    fields[index] = value
    fields[19] = 0
    wire = bytearray(HEADER.pack(*fields) + packet[64:])
    struct.pack_into("!I", wire, 52, zlib.crc32(wire))
    return bytes(wire)


class ProtocolTests(unittest.TestCase):
    def test_crc_check_and_exact_layout(self):
        self.assertEqual(zlib.crc32(b"123456789"), 0xCBF43926)
        self.assertEqual(HEADER.size, 64)
        p = packets()
        self.assertEqual([len(x)-64 for x in p], [1200]*7+[672])
        h, body = parse_packet(p[7])
        self.assertEqual((h.session_id, h.frame_id, h.timestamp_us), (SESSION, FRAME, STAMP))
        self.assertEqual((h.index, h.offset, h.frame_crc), (7, 8400, zlib.crc32(payload())))
        self.assertEqual(body, payload()[8400:])

    def test_out_of_order_and_duplicate_preserve_every_bit(self):
        r = Reassembler(SESSION)
        p = packets()
        self.assertIsNone(r.feed(p[7], PEER, 0.0))
        self.assertIsNone(r.feed(p[7], PEER, 0.01))
        complete = None
        for index in [4, 0, 6, 2, 1, 5, 3]:
            complete = r.feed(p[index], PEER, 0.02)
        self.assertEqual(complete.raw, payload())
        self.assertEqual(complete.frame_id, FRAME)
        self.assertEqual(r.duplicates, 1)

    def test_incomplete_reports_missing_indices(self):
        r = Reassembler(SESSION, timeout=1.0)
        r.feed(packets()[0], PEER, 5.0)
        with self.assertRaises(IncompleteFrame) as caught:
            r.expire(6.01)
        self.assertEqual(caught.exception.missing, [1, 2, 3, 4, 5, 6, 7])

    def test_corruption_and_truncation_are_rejected(self):
        p = bytearray(packets()[0]); p[-1] ^= 1
        for wire in [bytes(p), packets()[0][:-1], packets()[0]+b"x", b"VL9D"]:
            with self.subTest(size=len(wire)), self.assertRaises(ProtocolError):
                parse_packet(wire)

    def test_malformed_header_fields_with_valid_packet_crc(self):
        for index, value in [(0,b"FAKE"),(1,2),(2,2),(3,7),(4,63),(5,1),
                             (9,55),(10,41),(11,8),(12,7),(13,4),(14,1196),
                             (15,0),(16,1),(17,9088),(20,b"12345678")]:
            with self.subTest(index=index), self.assertRaises(ProtocolError):
                parse_packet(replace_field(packets()[0],index,value))

    def test_session_peer_and_frame_identity_never_splice(self):
        r = Reassembler(SESSION)
        r.feed(packets()[0], PEER, 0)
        for wire, peer in [(packets(session=7)[1],PEER), (packets(frame=1)[1],PEER),
                           (packets()[1],("192.168.77.9",50001)),
                           (packets()[1],("192.168.77.2",50002))]:
            with self.assertRaises(ProtocolError): r.feed(wire,peer,0.01)
        self.assertEqual(r.received, {0})

    def test_conflicting_duplicate_invalidates_assembly(self):
        r=Reassembler(SESSION); r.feed(packets()[0],PEER,0)
        raw=bytearray(payload()); raw[0] ^= 1
        conflicting=bytearray(packets(bytes(raw))[0])
        # Keep the original complete-frame CRC while changing one fragment.
        conflicting=replace_field(conflicting,18,zlib.crc32(payload()))
        with self.assertRaises(ProtocolError): r.feed(conflicting,PEER,0.01)
        with self.assertRaises(ProtocolError): r.feed(packets()[1],PEER,0.02)

    def test_changed_metadata_invalidates_assembly(self):
        r=Reassembler(SESSION); r.feed(packets()[0],PEER,0)
        with self.assertRaises(ProtocolError):
            r.feed(replace_field(packets()[1],8,STAMP+1000),PEER,0.01)

    def test_complete_frame_crc_is_independent_of_fragment_crc(self):
        r=Reassembler(SESSION)
        with self.assertRaises(ProtocolError):
            for p in packets(): r.feed(replace_field(p,18,0),PEER,0)

    def test_control_crc_endianness_and_identity(self):
        start=make_control(SESSION,1)
        self.assertEqual(len(start),24)
        self.assertEqual(start[:12],b"VL9C\x01\x01\x00\x18\x12\x34\xab\xcd")
        self.assertEqual(parse_control(start),(1,SESSION,0,0))
        ack=make_control(SESSION,2,FRAME,0xDEADBEEF)
        self.assertEqual(parse_control(ack),(2,SESSION,FRAME,0xDEADBEEF))
        for wire in [start[:-1],start+b"x",start[:10]+bytes([start[10]^1])+start[11:]]:
            with self.assertRaises(ProtocolError): parse_control(wire)
        with self.assertRaises(ProtocolError): make_control(0,1)


class DataTests(unittest.TestCase):
    def completed(self,raw=None):
        r=Reassembler(SESSION)
        for p in packets(raw): c=r.feed(p,PEER,0)
        return c

    def test_float_shape_invalids_and_nan_payload_bits(self):
        a=as_depth_array(payload())
        self.assertEqual(a.shape,(42,54)); self.assertEqual(a.dtype.itemsize,4)
        self.assertEqual(a.tobytes(),payload())
        self.assertEqual(valid_mask(a)[0,:9].tolist(),[False,False,False,False,False,False,False,True,True])

    def test_center_roi_and_matching_uart(self):
        import numpy as np
        a=np.full((42,54),np.float32(750.0),dtype='<f4')
        a[21,27]=np.float32(746.2); a[20,26]=np.float32(12000)
        a[22,28]=np.nan
        s=summarize(a,19001)
        self.assertEqual((s['center_x'],s['center_y'],s['center_valid'],s['roi_valid']),(27,21,1,7))
        self.assertEqual(s['center_text'],'746.2')
        line=f"[DEPTH] frame=19001 center=(27,21) center_mm=746.2 center_valid=1 roi_mean_mm={s['roi_mean_text']} valid=7/9"
        compare_uart(s,line)
        with self.assertRaises(ValueError): compare_uart(s,line.replace('19001','19002'))
        with self.assertRaises(ValueError): compare_uart(s,line.replace('746.2','846.2'))

    def test_no_valid_roi_is_na_not_invented_zero(self):
        import numpy as np
        s=summarize(np.full((42,54),12000,dtype='<f4'),1)
        self.assertEqual((s['center_text'],s['roi_mean_text'],s['roi_valid']),('NA','NA',0))

    def test_signaling_nan_bits_are_preserved_and_masked(self):
        raw=bytearray(payload()); struct.pack_into('<I',raw,0,0x7FA12345)
        a=as_depth_array(raw)
        self.assertFalse(valid_mask(a)[0,0])
        self.assertEqual(a.tobytes(),bytes(raw))

    def test_uart_snapshot_crc_timestamp_and_session_match_same_capture(self):
        with tempfile.TemporaryDirectory() as d:
            directory=save_frame(self.completed(),Path(d))
            _,meta=load_capture(directory); s=meta['summary']
            text=(f"[DEPTH] frame={FRAME} center=(27,21) center_mm={s['center_text']} "
                  f"center_valid={s['center_valid']} roi_mean_mm={s['roi_mean_text']} valid={s['roi_valid']}/9\n"
                  f"[E2 SNAPSHOT] frame={FRAME} timestamp_us=0x{STAMP:016X} bytes=9072 "
                  f"crc32={meta['frame_crc32'].upper()} center_raw_bits={s['center_raw_bits'].upper()}\n"
                  f"[E2 SESSION] host-selected={SESSION:08X}\n")
            compare_uart_capture(meta,text)
            with self.assertRaises(ValueError): compare_uart_capture(meta,text.replace(f'{STAMP:016X}','0000000000000000'))
            with self.assertRaises(ValueError): compare_uart_capture(meta,text.replace('host-selected=1234ABCD','host-selected=1234ABCE'))

    def test_save_reload_preserves_bits_and_rejects_tampering(self):
        import numpy as np
        with tempfile.TemporaryDirectory() as d:
            capture=save_frame(self.completed(),Path(d))
            a,meta=load_capture(capture)
            self.assertEqual(a.tobytes(),payload())
            self.assertEqual(meta['frame_id'],FRAME)
            self.assertEqual((capture/'depth_zf32le.bin').stat().st_size,9072)
            a.view('<u4')[0,0] ^= 1
            np.save(capture/'depth.npy',a,allow_pickle=False)
            with self.assertRaises(ValueError): load_capture(capture)

    def test_static_heatmap_uses_native_grid_and_pixel_inspection(self):
        import matplotlib
        matplotlib.use('Agg')
        from visualize import create_figure, pixel_text
        a=as_depth_array(payload()); original=a.tobytes()
        fig,ax,image=create_figure(a,{'frame_id':FRAME,'session_id':SESSION,'timestamp_us':STAMP})
        self.assertEqual(image.get_array().shape,(42,54))
        self.assertEqual(image.get_interpolation(),'nearest')
        self.assertIn('invalid',pixel_text(a,0,0))
        self.assertIn('mm',pixel_text(a,7,0))
        self.assertEqual(a.tobytes(),original)
        with tempfile.TemporaryDirectory() as d:
            fig.savefig(Path(d)/'TEST_FIXTURE_ONLY.png')


if __name__ == '__main__': unittest.main()
