#!/usr/bin/env python3
"""Request, validate and save ONE real E2 ZF32 depth frame. No NIC configuration."""
import argparse
import json
from pathlib import Path
import secrets
import socket
import time
from protocol import Reassembler, ProtocolError, make_control
from depth_data import save_frame, compare_uart_capture


def receive_one(sock,session,output,board,timeout=90.0,fragment_timeout=2.0,
                uart_log=None,clock=time.monotonic):
    assembly=Reassembler(session,timeout=fragment_timeout,expected_peer=board)
    sock.settimeout(0.1)
    start=clock(); last_start=start-1.0; rejected=0
    print(f'E2 WAIT session={session:08x} board={board[0]}:{board[1]} timeout={timeout}s',flush=True)
    while clock()-start<timeout:
        now=clock(); assembly.expire(now)
        # Only START is repeated. No fragment retries or request for another frame.
        if assembly.started is None and now-last_start>=0.5:
            sock.sendto(make_control(session,1),board); last_start=now
        try: wire,peer=sock.recvfrom(2048)
        except socket.timeout: continue
        try: frame=assembly.feed(wire,peer,clock())
        except ProtocolError as error:
            if assembly.failed: raise
            rejected+=1
            if rejected<=10: print(f'E2 REJECT peer={peer} {error}',flush=True)
            continue
        if frame is None: continue
        directory=save_frame(frame,output)
        meta=json.loads((directory/'metadata.json').read_text())
        summary=meta['summary']
        if uart_log is not None:
            compare_uart_capture(meta,Path(uart_log).read_text())
            print(f'UART MATCH frame={frame.frame_id} center/ROI/valid counts/CRC/timestamp/session',flush=True)
        else:
            print('UART comparison pending; record serial output and use visualize.py --uart-log',flush=True)
        sock.sendto(make_control(session,2,frame.frame_id,frame.frame_crc),board)
        print(f'E2 COMPLETE session={session:08x} frame={frame.frame_id} timestamp_us={frame.timestamp_us} '
              f'shape=42x54 bytes=9072 crc32={frame.frame_crc:08X} fragments=8 '
              f'duplicates={assembly.duplicates} rejected={rejected}',flush=True)
        print(f"[HOST DEPTH] frame={frame.frame_id} center=(27,21) center_mm={summary['center_text']} "
              f"center_valid={summary['center_valid']} roi_mean_mm={summary['roi_mean_text']} "
              f"valid={summary['roi_valid']}/9",flush=True)
        print(f'SAVED {directory}',flush=True)
        return directory
    assembly.expire(clock())
    raise TimeoutError(f'no complete E2 frame within {timeout}s; check E2 ELF, UART, link, IP and receiver/firewall')


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bind',default='192.168.77.1')
    parser.add_argument('--port',type=int,default=50000)
    parser.add_argument('--board',default='192.168.77.2')
    parser.add_argument('--board-port',type=int,default=50001)
    parser.add_argument('--output',type=Path,default=Path('captures/ethernet_e2'))
    parser.add_argument('--timeout',type=float,default=90.0)
    parser.add_argument('--fragment-timeout',type=float,default=2.0)
    parser.add_argument('--session',type=lambda s:int(s,0),help='optional nonzero uint32; normally fresh random nonce')
    parser.add_argument('--uart-log',type=Path,help='optional recorded UART log for SAME-frame validation')
    args=parser.parse_args()
    session=args.session if args.session is not None else secrets.randbelow(0xffffffff)+1
    if not (0<session<=0xffffffff and 0<args.port<=65535 and 0<args.board_port<=65535 and
            args.timeout>0 and args.fragment_timeout>0): parser.error('invalid session, port or timeout')
    try:
        with socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as sock:
            sock.bind((args.bind,args.port))
            print(f'LISTEN {args.bind}:{args.port}; close the E1 receiver on this port first',flush=True)
            receive_one(sock,session,args.output,(args.board,args.board_port),args.timeout,
                        args.fragment_timeout,args.uart_log)
    except (OSError,ValueError,TimeoutError) as error:
        parser.exit(1,f'E2 ERROR: {error}\nNo partial/replaced depth image is accepted. Reset E2 manually before a new attempt.\n')


if __name__=='__main__': main()
