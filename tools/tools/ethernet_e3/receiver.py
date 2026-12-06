"""Receive the continuous E3 stream with bounded reassembly and optional recording."""
import argparse
import errno
import json
from pathlib import Path
from queue import Empty, Full, Queue
import secrets
import socket
import threading
import time

from .protocol import Assembler, ProtocolError, control, status

HOST = ('192.168.77.1', 50000)
BOARD = ('192.168.77.2', 50001)


class Recorder:
    """A bounded disk writer. Only complete frames enter the recording."""
    def __init__(self, directory, capacity=8):
        if capacity < 1:
            raise ValueError('recording capacity must be positive')
        self.directory = Path(directory)
        self.directory.mkdir(parents=True, exist_ok=False)
        self.pending = Queue(capacity)
        self.lock = threading.Lock()
        self.dropped = self.written = self.high_water = 0
        self.error = None
        self.stop = threading.Event()
        self.worker = threading.Thread(target=self._write, name='depth-recorder')
        self.worker.start()

    def offer(self, frame):
        with self.lock:
            if self.error is not None or self.stop.is_set():
                self.dropped += 1
                return
            try:
                self.pending.put_nowait(frame)
                self.high_water = max(self.high_water, self.pending.qsize())
            except Full:
                self.dropped += 1

    def statistics(self):
        with self.lock:
            return dict(recorded=self.written, recording_dropped=self.dropped,
                        recording_high_water=self.high_water, recording_error=self.error)

    def _write(self):
        in_progress = False
        try:
            import numpy as np

            with (self.directory / 'frames.jsonl').open('x') as index:
                while not self.stop.is_set() or not self.pending.empty():
                    try:
                        frame = self.pending.get(timeout=.05)
                    except Empty:
                        continue
                    in_progress = True
                    path = f'{frame.session:08x}_{frame.sequence:010d}.npy'
                    depth = np.frombuffer(frame.raw, dtype='<f4').reshape(42, 54)
                    temporary = self.directory / (path + '.tmp')
                    with temporary.open('xb') as output:
                        np.save(output, depth, allow_pickle=False)
                    temporary.rename(self.directory / path)
                    index.write(json.dumps(dict(file=path, session=frame.session,
                        sequence=frame.sequence, frame_id=frame.frame_id,
                        timestamp_us=frame.timestamp_us, received_monotonic_ns=frame.received_ns,
                        crc32=f'{frame.crc:08x}', width=54, height=42, units='mm',
                        dtype='<f4', invalid='finite and 0 < mm < 12000 defines validity')) + '\n')
                    with self.lock:
                        self.written += 1
                    in_progress = False
        except (ImportError, OSError, ValueError) as exc:
            with self.lock:
                self.error = str(exc)
                self.dropped += int(in_progress)
                while not self.pending.empty():
                    self.pending.get_nowait()
                    self.dropped += 1

    def close(self):
        with self.lock:
            self.stop.set()
        self.worker.join()


class Receiver:
    def __init__(self, bind=HOST, board=BOARD, on_frame=lambda frame: None, on_stats=lambda report: None):
        self.bind, self.board = bind, board
        self.on_frame, self.on_stats = on_frame, on_stats
        self.session = secrets.randbelow(0xffffffff) + 1
        self.assembler = Assembler(self.session)
        self.board_stats = None
        self.udp_bytes = self.wrong_peer = self.status_rejected = 0
        self.first = self.last_frame = None
        self.first_board_stats = None
        self.min_offset_ms = self.relative_delay_ms = None
        self.sensor_origin_us = None
        self.window_time = time.monotonic()
        self.window_complete = 0
        self.window_bytes = 0
        self.fps = self.bandwidth_mbps = 0.0

    def handle(self, wire, peer, now):
        if peer != self.board:
            self.wrong_peer += 1
            return
        self.udp_bytes += len(wire)
        if wire.startswith(b'VL9S'):
            try:
                update = status(wire, self.session)
            except ProtocolError:
                self.status_rejected += 1
                return
            previous = self.board_stats
            if previous is None or (not previous['final'] and
                (update['uptime_ms'] - previous['uptime_ms']) % (1 << 32) < 1 << 31):
                self.board_stats = update
                if self.first_board_stats is None:
                    self.first_board_stats = update
                self.assembler.board_sent = update['sent']
            return
        frame = self.assembler.feed(wire, now)
        if frame is None:
            return
        if self.first is None:
            self.first, self.sensor_origin_us = now, frame.timestamp_us
        self.last_frame = now
        offset = (now - self.first) * 1000 - (frame.timestamp_us - self.sensor_origin_us) / 1000
        self.min_offset_ms = offset if self.min_offset_ms is None else min(self.min_offset_ms, offset)
        self.relative_delay_ms = offset - self.min_offset_ms
        self.on_frame(frame)

    def report(self, now, *, final=False):
        a = self.assembler
        elapsed = now - self.window_time
        if elapsed > 0.05:
            self.fps = (a.complete - self.window_complete) / elapsed
            self.bandwidth_mbps = (self.udp_bytes - self.window_bytes) * 8 / elapsed / 1e6
            self.window_time, self.window_complete, self.window_bytes = now, a.complete, self.udp_bytes
        duration = (self.last_frame - self.first) if self.first is not None else 0
        board = self.board_stats
        board_window = None
        if board and self.first_board_stats:
            first = self.first_board_stats
            delta = lambda key: (board[key] - first[key]) % (1 << 32)
            ms = delta('uptime_ms')
            if ms:
                board_window = dict(seconds=round(ms/1000, 3), capture_fps=round(delta('captured')*1000/ms, 2),
                    processed_fps=round(delta('processed')*1000/ms, 2), sensor_gaps=delta('sensor_missing'),
                    service_cpu_percent=round(delta('service_us_total')/(ms*10), 2),
                    udp_mbps=round(delta('udp_bytes')*8/(ms*1000), 3))
        # A first fragment can exist before board DMA completes that frame.
        # A received final status defines the exact transmitted denominator.
        limit = board['sent'] if board and board['final'] else max(a.highest, a.board_sent)
        result = dict(session=f'{self.session:08x}', complete=a.complete, missing=max(0, limit-a.complete),
                      final_board_status=bool(board and board['final']), fps=round(self.fps, 2),
                      average_fps=round((a.complete-1)/duration, 2) if duration else 0.0,
                      udp_mbps=round(self.bandwidth_mbps, 3), udp_bytes=self.udp_bytes,
                      relative_delay_ms=None if self.relative_delay_ms is None else round(self.relative_delay_ms, 2),
                      duplicate_packets=a.duplicates, duplicate_frames=a.duplicate_frames,
                      out_of_order_frames=a.out_of_order, late_packets=a.late,
                      expired=a.expired, pending=len(a.pending), evicted=a.evicted, conflicts=a.conflicts,
                      crc_rejections=a.fragment_crc_errors + a.frame_crc_errors,
                      rejects=a.rejected, wrong_peer=self.wrong_peer, status_rejected=self.status_rejected,
                      board=board, board_window=board_window, final=final)
        self.on_stats(result)
        return result

    def run(self, stop, duration=None, startup_timeout=30):
        if duration is not None and duration <= 0:
            raise ValueError('duration must be positive')
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
            sock.bind(self.bind)
            sock.settimeout(.025)
            start = self.window_time = time.monotonic()
            last_control = last_report = start - 1
            stopping = None
            while True:
                now = time.monotonic()
                self.assembler.expire(now)
                if stopping is None and (stop.is_set() or (duration and self.first is not None and
                                                            now - self.first >= duration)):
                    stopping = now
                    last_control = now - 1
                if stopping is None and self.first is None and now - start >= startup_timeout:
                    self.report(now, final=True)
                    raise TimeoutError('no complete E3 frame before startup timeout')
                if stopping is None and self.last_frame is not None and now - self.last_frame >= 5:
                    self.report(now, final=True)
                    raise TimeoutError('E3 stream stopped delivering complete frames for 5 seconds')
                if stopping is not None and (now - stopping >= 1.2 or
                    (self.board_stats and self.board_stats['final'] and now - stopping >= .3)):
                    break
                if now - last_control >= (1 if stopping is None else .25):
                    try:
                        sock.sendto(control(self.session, 1 if stopping is None else 3), self.board)
                    except OSError as exc:
                        if exc.errno not in (errno.ENETUNREACH, errno.EHOSTUNREACH, errno.ENETDOWN):
                            raise
                    last_control = now
                if now - last_report >= 1:
                    self.report(now)
                    last_report = now
                try:
                    wire, peer = sock.recvfrom(2048)
                except socket.timeout:
                    continue
                self.handle(wire, peer, time.monotonic())
        return self.report(time.monotonic(), final=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bind', default=HOST[0])
    parser.add_argument('--port', type=int, default=HOST[1])
    parser.add_argument('--board', default=BOARD[0])
    parser.add_argument('--board-port', type=int, default=BOARD[1])
    parser.add_argument('--duration', type=float, default=30)
    parser.add_argument('--output', type=Path, help='new recording directory')
    args = parser.parse_args()
    if not 0 < args.duration or not all(0 < port <= 65535 for port in (args.port, args.board_port)):
        parser.error('positive duration and valid ports required')
    recorder = None
    try:
        recorder = Recorder(args.output) if args.output else None
        if recorder:
            report = lambda r: print(json.dumps(dict(r, **recorder.statistics())), flush=True)
        else:
            report = lambda r: print(json.dumps(r), flush=True)
        receiver = Receiver((args.bind, args.port), (args.board, args.board_port),
                            recorder.offer if recorder else lambda frame: None, report)
        result = receiver.run(threading.Event(), args.duration)
        if not result['complete']:
            raise RuntimeError('no complete frame')
    except KeyboardInterrupt:
        pass
    except (RuntimeError, OSError, ValueError) as exc:
        parser.exit(1, f'E3: {exc}\n')
    finally:
        if recorder:
            recorder.close()
            print(json.dumps(recorder.statistics()), flush=True)
    if recorder and recorder.error:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
