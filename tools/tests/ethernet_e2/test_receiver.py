"""Exercise the real one-shot receive loop with an in-memory socket boundary."""
from pathlib import Path
import socket
import sys
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tools/ethernet_e2'))
from protocol import parse_control, ProtocolError, IncompleteFrame
from test_protocol import packets, SESSION, PEER, FRAME, payload
from receiver import receive_one
from depth_data import load_capture


class FakeSocket:
    def __init__(self,wires): self.wires=list(wires); self.sent=[]; self.now=0
    def settimeout(self,value): self.timeout=value
    def sendto(self,wire,peer): self.sent.append((wire,peer)); return len(wire)
    def recvfrom(self,size):
        self.now+=0.01 if self.wires else self.timeout
        if not self.wires: raise socket.timeout()
        return self.wires.pop(0),PEER
    def clock(self): return self.now


class ReceiverTests(unittest.TestCase):
    def test_reassembled_frame_saved_before_matching_ack(self):
        p=packets(); s=FakeSocket([p[i] for i in [7,7,4,0,6,2,1,5,3]])
        with tempfile.TemporaryDirectory() as d:
            directory=receive_one(s,SESSION,Path(d),PEER,clock=s.clock,timeout=1)
            a,meta=load_capture(directory)
            self.assertEqual(a.tobytes(),payload()); self.assertEqual(meta['frame_id'],FRAME)
            self.assertEqual(parse_control(s.sent[0][0]),(1,SESSION,0,0))
            self.assertEqual(parse_control(s.sent[-1][0])[:3],(2,SESSION,FRAME))
            self.assertEqual(len(list(Path(d).iterdir())),1)

    def test_incomplete_does_not_ack_or_save_partial_array(self):
        s=FakeSocket([packets()[0]])
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(IncompleteFrame):
                receive_one(s,SESSION,Path(d),PEER,clock=s.clock,timeout=1,fragment_timeout=0.2)
            self.assertFalse(list(Path(d).iterdir()))
            self.assertFalse(any(parse_control(w)[0]==2 for w,_ in s.sent))

    def test_missing_sender_has_bounded_deadline(self):
        s=FakeSocket([])
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(TimeoutError):
                receive_one(s,SESSION,Path(d),PEER,clock=s.clock,timeout=0.3)
            self.assertLessEqual(s.now,0.5)


if __name__=='__main__': unittest.main()
