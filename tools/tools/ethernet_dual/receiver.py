"""Run a headless dual-stream receiver and print per-sensor JSON health."""
import argparse
import json
import threading
import time

from tools.ethernet_e3.protocol import ProtocolError
from tools.ethernet_e3.receiver import BOARD, HOST, Receiver as E3Receiver

from .model import SensorMetrics
from .protocol import DualAssembler, SENSORS, parse_status
from .recording import DualRecorder


class Receiver(E3Receiver):
    """Reuse the E3 socket, peer, keepalive, lease and graceful STOP loop."""
    def __init__(self, bind=HOST, board=BOARD, on_frame=lambda frame: None, on_stats=lambda stats: None):
        super().__init__(bind, board, on_frame, on_stats)
        self.assembler = DualAssembler(self.session)
        self.status_by_sensor = [None, None]
        self.metrics = [SensorMetrics(), SensorMetrics()]
        self.rates = [(time.monotonic(), 0, 0.0) for _ in SENSORS]

    def handle(self, wire, peer, now):
        if peer != self.board:
            self.wrong_peer += 1
            return
        self.udp_bytes += len(wire)
        if wire.startswith(b'VL9S'):
            try:
                sensor, stats = parse_status(wire, self.session)
                self.assembler.accept_version(wire[4])
            except ProtocolError:
                self.status_rejected += 1
                return
            previous = self.status_by_sensor[sensor]
            if previous and (previous['final'] or
                (stats['uptime_ms']-previous['uptime_ms']) % (1 << 32) >= 1 << 31):
                return
            self.status_by_sensor[sensor] = stats
            self.assembler.streams[sensor].board_sent = stats['sent']
            expected = self.status_by_sensor if wire[4] == 3 else [stats]
            self.board_stats = {'final': all(entry and entry['final'] for entry in expected)}
            return
        frame = self.assembler.feed(wire, now)
        if frame is not None:
            if self.first is None:
                self.first = now
            self.last_frame = now
            self.metrics[frame.sensor].observe(frame)
            self.on_frame(frame)

    def report(self, now, *, final=False):
        self.assembler.expire(now)
        sensors = []
        for sensor, stream in enumerate(self.assembler.streams):
            previous, received, fps = self.rates[sensor]
            if now-previous >= .1:
                fps = (stream.complete-received) / (now-previous)
                self.rates[sensor] = now, stream.complete, fps
            metrics = self.metrics[sensor]
            age = metrics.age(now)
            sensors.append(dict(sensor=sensor, complete=stream.complete, missing=stream.missing,
                acquisition_fps=round(metrics.acquisition_fps(now), 3), receive_fps=round(fps, 3),
                age_s=None if age is None else round(age, 3),
                frame_id=None if metrics.latest is None else metrics.latest.frame_id,
                board_timestamp_us=None if metrics.latest is None else metrics.latest.timestamp_us,
                frame_crc32=None if metrics.latest is None else f'{metrics.latest.crc:08x}',
                expired=stream.expired, evicted=stream.evicted, conflicts=stream.conflicts,
                duplicates=stream.duplicates, frame_crc_errors=stream.frame_crc_errors,
                pending=len(stream.pending), board=self.status_by_sensor[sensor]))
        report = dict(session=f'{self.session:08x}', version=self.assembler.version, sensors=sensors,
                      udp_bytes=self.udp_bytes, fragment_crc_errors=self.assembler.fragment_crc_errors,
                      rejects=self.assembler.rejected, status_rejected=self.status_rejected,
                      wrong_peer=self.wrong_peer, final=final,
                      final_board_status=bool(self.board_stats and self.board_stats['final']))
        self.on_stats(report)
        return report


def endpoints(parser):
    parser.add_argument('--bind', default=HOST[0])
    parser.add_argument('--port', type=int, default=HOST[1])
    parser.add_argument('--board', default=BOARD[0])
    parser.add_argument('--board-port', type=int, default=BOARD[1])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    endpoints(parser)
    parser.add_argument('--seconds', type=float, default=60)
    parser.add_argument('--record')
    args = parser.parse_args()
    record = DualRecorder(args.record) if args.record else None
    rx = Receiver((args.bind, args.port), (args.board, args.board_port),
                  record.offer if record else (lambda frame: None),
                  lambda stats: print(json.dumps(stats), flush=True))
    try:
        rx.run(threading.Event(), duration=args.seconds)
    except (OSError, ValueError) as exc:
        parser.exit(1, f'{exc}\n')
    finally:
        if record:
            record.close()
            print(json.dumps({'recording': record.statistics()}), flush=True)


if __name__ == '__main__':
    main()
