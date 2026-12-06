#!/usr/bin/env python3
"""Run actual C serializer with sanitizers and compare every byte to Python."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/'tools/ethernet_e2'))
sys.path.insert(0,str(ROOT/'tests/ethernet_e2'))
from test_protocol import packets, payload, SESSION, PEER
from protocol import Reassembler


def main():
    variant=ROOT/'platform/FSBL/eth_e2'
    with tempfile.TemporaryDirectory(prefix='e2-wire-test-') as temporary:
        binary=Path(temporary)/'wire_fixture'
        command=['gcc','-std=c11','-g','-O1','-Wall','-Wextra','-Werror',
                 '-fsanitize=address,undefined','-fno-sanitize-recover=all',
                 '-I'+str(variant/'Inc'),str(variant/'Src/depth_protocol.c'),
                 str(ROOT/'tests/ethernet_e2/wire_fixture.c'),'-o',str(binary)]
        subprocess.run(command,check=True)
        env=os.environ.copy(); env['ASAN_OPTIONS']='detect_leaks=0:halt_on_error=1'
        output=subprocess.run([str(binary)],check=True,capture_output=True,env=env,timeout=5).stdout
        wires=[]; position=0
        while position<len(output):
            length=int.from_bytes(output[position:position+2],'big'); position+=2
            wires.append(output[position:position+length]); position+=length
        assert position==len(output) and wires==packets(), 'C/Python byte-level wire disagreement'
        receiver=Reassembler(SESSION)
        complete=None
        for index in [7,2,4,0,6,1,3,5]: complete=receiver.feed(wires[index],PEER,0)
        assert complete.raw==payload(), 'C float bit patterns not preserved'
    print('PASS actual C CRC/snapshot ownership/tick-wrap/serialization/control assertions (ASan/UBSan)')
    print('PASS all 8 C datagrams byte-identical to independent Python struct/zlib vectors')
    print('PASS shuffled C packets reconstruct exact original 9072-byte float bit patterns')


if __name__=='__main__': main()
