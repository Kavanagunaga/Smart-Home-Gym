#!/usr/bin/env python3
"""E1 exact-payload receiver/acknowledger; Python standard library only.

This does not configure an interface or implement depth-frame streaming.
"""
import argparse
import socket
import sys

TEST_PAYLOAD = b"VL53L9_ETH_TEST_V1"
ACK_PAYLOAD = b"VL53L9_ETH_ACK_V1"


def validate_datagram(data, source_ip, expected_source):
    if source_ip != expected_source:
        raise ValueError(f"unexpected source {source_ip}, expected {expected_source}")
    if data != TEST_PAYLOAD:
        raise ValueError(f"unexpected payload bytes={len(data)} value={data!r}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="192.168.77.1")
    parser.add_argument("--port", type=int, default=50000)
    parser.add_argument("--expect-source", default="192.168.77.2")
    parser.add_argument("--count", type=int, default=0, help="valid packets before exit; 0 means unlimited")
    parser.add_argument("--timeout", type=float, default=0, help="receive timeout in seconds; 0 means unlimited")
    args = parser.parse_args(argv)
    if not 0 <= args.port <= 65535 or args.count < 0 or args.timeout < 0:
        parser.error("port must be 0..65535; count and timeout must be nonnegative")
    accepted = 0
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver:
            receiver.bind((args.bind, args.port))
            receiver.settimeout(args.timeout or None)
            host, port = receiver.getsockname()
            print(f"LISTEN bind={host} port={port} expect_source={args.expect_source}", flush=True)
            while args.count == 0 or accepted < args.count:
                data, peer = receiver.recvfrom(65535)
                try:
                    validate_datagram(data, peer[0], args.expect_source)
                except ValueError as error:
                    print(f"REJECT from={peer[0]}:{peer[1]} {error}", file=sys.stderr, flush=True)
                    continue
                accepted += 1
                receiver.sendto(ACK_PAYLOAD, peer)
                print(f"UDP OK count={accepted} from={peer[0]}:{peer[1]} bytes={len(data)} "
                      f"payload={data.decode('ascii')!r} ack_bytes={len(ACK_PAYLOAD)}", flush=True)
    except KeyboardInterrupt:
        print(f"STOP valid_packets={accepted}", flush=True)
        return 0
    except (OSError, TimeoutError) as error:
        print(f"RECEIVER ERROR: {error}; check the selected interface/IP, port and firewall.", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
