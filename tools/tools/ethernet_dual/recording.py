"""Keep original E3 .npy recordings in separate directories per sensor."""
import heapq
import json
from pathlib import Path
import zlib

import numpy as np

from tools.ethernet_e3.protocol import HEIGHT, WIDTH
from tools.ethernet_e3.receiver import Recorder

from .protocol import Frame, LEGACY_SENSOR, SENSORS


class DualRecorder:
    def __init__(self, directory):
        directory = Path(directory)
        directory.mkdir(parents=True, exist_ok=False)
        self.writers = []
        try:
            for sensor in SENSORS:
                self.writers.append(Recorder(directory / f'sensor_{sensor}'))
        except (OSError, RuntimeError):
            self.close()
            raise

    def offer(self, frame):
        self.writers[frame.sensor].offer(frame)

    def statistics(self):
        return [writer.statistics() for writer in self.writers]

    def close(self):
        for writer in self.writers:
            writer.close()


def read_index(directory, sensor, version):
    with (directory / 'frames.jsonl').open() as index:
        for line in index:
            data = json.loads(line)
            name = data['file']
            if name != Path(name).name:
                raise ValueError('invalid recording filename')
            values = np.load(directory / name, allow_pickle=False)
            if values.shape != (HEIGHT, WIDTH) or values.dtype != np.dtype('<f4'):
                raise ValueError(f'invalid depth shape or dtype in {name}')
            raw = values.tobytes()
            crc = zlib.crc32(raw)
            if crc != int(data['crc32'], 16) or data.get('units') != 'mm':
                raise ValueError(f'invalid recording CRC or units in {name}')
            yield Frame(data['session'], data['sequence'], data['frame_id'], data['timestamp_us'],
                        crc, raw, data['received_monotonic_ns'], sensor, version)


def playback(directory):
    directory = Path(directory)
    if (directory / 'frames.jsonl').is_file():
        yield from read_index(directory, LEGACY_SENSOR, 2)
    else:
        sources = [read_index(directory / f'sensor_{sensor}', sensor, 3) for sensor in SENSORS]
        yield from heapq.merge(*sources, key=lambda frame: frame.received_ns)
