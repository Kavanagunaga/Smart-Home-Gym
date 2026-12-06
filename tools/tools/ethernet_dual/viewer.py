"""Two fixed-position VL53L9CX depth maps with shared scale and original-data recording."""
import argparse
from dataclasses import replace
from datetime import datetime
from pathlib import Path
import sys
import threading
import time

import numpy as np
from PyQt5.QtCore import QTimer
from PyQt5.QtWidgets import (
    QApplication, QCheckBox, QComboBox, QFileDialog, QHBoxLayout, QLabel,
    QMainWindow, QPushButton, QSpinBox, QVBoxLayout, QWidget,
)

from tools.ethernet_e3.protocol import HEIGHT, WIDTH
from tools.ethernet_e3.viewer import DepthView, invalid_overlay, load_e2, render, valid

from .model import SENSOR_PANELS, STALE_SECONDS, SensorMetrics
from .protocol import Frame, LEGACY_SENSOR
from .receiver import Receiver, endpoints
from .recording import DualRecorder, playback


class Plot(DepthView):
    def __init__(self, painted):
        super().__init__(False)
        self.painted = painted

    def paintEvent(self, event):
        super().paintEvent(event)
        if self.frame is not None and self.image is not None and self.isVisible():
            self.painted(self.frame, time.monotonic())


class Viewer(QMainWindow):
    def __init__(self, bind, board, source=None):
        super().__init__()
        self.bind, self.board, self.source = bind, board, source
        self.lock = threading.Lock()
        self.metrics = [SensorMetrics(), SensorMetrics()]
        self.stats = self.error = self.worker = self.stop = self.recorder = self.drain = None
        self.closing = False
        self.play_start = self.play_origin = self.next_frame = None
        self.setWindowTitle('VL53L9CX · Dual depth')
        self.resize(1160, 620)

        body = QWidget()
        self.setCentralWidget(body)
        layout = QVBoxLayout(body)
        controls = QHBoxLayout()
        self.start = QPushButton('Start receiving')
        self.start.clicked.connect(self.toggle_receive)
        self.record = QPushButton('Record original ZF32')
        self.record.setCheckable(True)
        self.record.toggled.connect(self.toggle_record)
        self.mode = QComboBox()
        self.mode.addItems(('Measured depth', 'Presentation'))
        self.smooth = QCheckBox('Interpolate presentation')
        self.mask = QCheckBox('Highlight invalid')
        self.mask.setChecked(True)
        for control in (self.start, self.record, self.mode, self.smooth, self.mask):
            controls.addWidget(control)
        self.start.setEnabled(source is None)
        self.record.setEnabled(source is None)
        self.scale = []
        for title, minimum, maximum, default in (
            ('Min', 0, 11999, 300), ('Max', 1, 12000, 3000),
        ):
            spin = QSpinBox()
            spin.setRange(minimum, maximum)
            spin.setValue(default)
            spin.setSuffix(' mm')
            controls.addWidget(QLabel(title))
            controls.addWidget(spin)
            self.scale.append(spin)
        layout.addLayout(controls)
        panels = QHBoxLayout()
        self.views, self.readouts, self.captions = [], [], []
        for sensor, title in SENSOR_PANELS:
            panel = QVBoxLayout()
            caption = QLabel(f'<b>{title} · id={sensor}</b>')
            self.captions.append(caption)
            panel.addWidget(caption)
            view = Plot(lambda frame, now, sensor=sensor: self.presented(sensor, frame, now))
            self.views.append(view)
            panel.addWidget(view, 1)
            readout = QLabel('Waiting for a complete frame')
            readout.setWordWrap(True)
            self.readouts.append(readout)
            panel.addWidget(readout)
            panels.addLayout(panel, 1)
        layout.addLayout(panels, 1)
        self.health = QLabel()
        self.health.setWordWrap(True)
        layout.addWidget(self.health)
        for signal in (self.mode.currentIndexChanged, self.smooth.toggled, self.mask.toggled,
                       self.scale[0].valueChanged, self.scale[1].valueChanged):
            signal.connect(self.redraw)
        self.timer = QTimer(self)
        self.timer.timeout.connect(self.tick)
        self.timer.start(16)

    def presented(self, sensor, frame, now):
        with self.lock:
            self.metrics[sensor].present(frame, now)

    def redraw(self):
        lower, upper = self.scale
        low, high = lower.value(), upper.value()
        if low >= high:
            if self.sender() is upper:
                low = high - 1
                lower.setValue(low)
            else:
                high = low + 1
                upper.setValue(high)
        styled = self.mode.currentIndex() == 1
        self.smooth.setEnabled(styled)
        for view in self.views:
            if view.styled != styled:
                view.styled = styled
                view.bar = render(np.arange(1, 257, dtype='f4').reshape(1, -1), 1, 256, styled, False)
            view.low, view.high = low, high
            view.smooth = styled and self.smooth.isChecked()
            self.draw_frame(view)

    def draw_frame(self, view):
        if view.depth is not None:
            view.image = render(view.depth, view.low, view.high, view.styled, self.mask.isChecked())
            view.black = invalid_overlay(view.depth) if view.smooth else None
        view.update()

    def accept_frame(self, frame):
        with self.lock:
            self.metrics[frame.sensor].observe(frame)
            if self.recorder:
                self.recorder.offer(frame)

    def accept_stats(self, stats):
        with self.lock:
            self.stats = stats

    def receive(self):
        try:
            Receiver(self.bind, self.board, self.accept_frame, self.accept_stats).run(self.stop)
        except (OSError, ValueError) as exc:
            with self.lock:
                self.error = str(exc)

    def toggle_receive(self):
        if self.worker:
            self.stop.set()
            self.start.setEnabled(False)
            self.start.setText('Stopping…')
            return
        with self.lock:
            self.metrics = [SensorMetrics(), SensorMetrics()]
            self.stats = self.error = None
        for view in self.views:
            view.frame = view.depth = view.image = view.black = None
            view.update()
        self.stop = threading.Event()
        self.worker = threading.Thread(target=self.receive, name='dual-depth-udp')
        self.worker.start()
        self.start.setText('Stop receiving')

    def toggle_record(self, enabled):
        if enabled:
            parent = QFileDialog.getExistingDirectory(self, 'Choose recording directory')
            if parent:
                try:
                    stamp = datetime.now().strftime('%Y%m%d_%H%M%S_%f')
                    with self.lock:
                        self.recorder = DualRecorder(Path(parent) / f'dual_depth_{stamp}')
                    return
                except (OSError, RuntimeError) as exc:
                    self.statusBar().showMessage(str(exc))
            self.record.setChecked(False)
        else:
            with self.lock:
                recorder, self.recorder = self.recorder, None
            if recorder:
                self.record.setEnabled(False)
                self.drain = threading.Thread(target=recorder.close, name='dual-depth-disk-drain')
                self.drain.start()

    def tick_playback(self, now):
        try:
            if self.play_start is None:
                self.next_frame = next(self.source, None)
                self.play_origin = self.next_frame.received_ns if self.next_frame else 0
                self.play_start = now
            for _ in range(8):
                frame = self.next_frame
                if frame is None:
                    self.health.setText('Playback complete')
                    break
                if now-self.play_start < (frame.received_ns-self.play_origin)/1e9:
                    break
                self.accept_frame(replace(frame, received_ns=int(now*1e9)))
                self.next_frame = next(self.source, None)
        except (OSError, ValueError, KeyError) as exc:
            self.error = str(exc)
            self.next_frame = None

    def tick(self):
        now = time.monotonic()
        if self.source is not None:
            self.tick_playback(now)
        with self.lock:
            stats, error, recording = self.stats, self.error, self.recorder
            samples = [(m.latest, m.age(now), m.received, m.acquisition_fps(now),
                        m.displayed_fps(now)) for m in self.metrics]
        for sensor, (frame, age, received, acquisition, displayed) in enumerate(samples):
            view = self.views[sensor]
            network = stats['sensors'][sensor] if stats else {}
            board = network.get('board') or {}
            if frame is None:
                self.readouts[sensor].setText(
                    f'Waiting for a complete frame\nReceived 0  ·  UDP missing {network.get("missing", 0)}'
                    f'  ·  Queue drops {board.get("queue_dropped", 0)}')
                continue
            if frame is not view.frame:
                view.frame = frame
                view.depth = np.frombuffer(frame.raw, dtype='<f4').reshape(HEIGHT, WIDTH)
                good = valid(view.depth)
                center = view.depth[HEIGHT//2, WIDTH//2]
                view.measurement = (f'Center {center:.1f} mm' if valid(center) else 'Center invalid')
                view.measurement += f'  ·  Valid {np.count_nonzero(good)}/{WIDTH*HEIGHT}'
                self.draw_frame(view)
            text = (f'{view.measurement}\nFrame {frame.frame_id}  ·  Seq {frame.sequence}  ·  Received {received}'
                    f'  ·  UDP missing {network.get("missing", 0)}'
                    f'  ·  Queue drops {board.get("queue_dropped", 0)}  ·  Sensor gaps {board.get("sensor_missing", 0)}\n'
                    f'Acquisition {acquisition:.1f} fps  ·  Receive {network.get("receive_fps", 0):.1f} fps'
                    f'  ·  Display {displayed:.1f} fps  ·  Age {age:.2f} s')
            if age >= STALE_SECONDS and self.source is None:
                text += '  ·  STALE'
            if frame.version == 2:
                text += '  ·  Legacy E3'
            elif frame.version == 1:
                text += '  ·  E2 snapshot'
            self.readouts[sensor].setText(text)
        if stats:
            health = f'UDP CRC rejects {stats["fragment_crc_errors"] + sum(s["frame_crc_errors"] for s in stats["sensors"])}'
            if recording:
                for sensor, report in enumerate(recording.statistics()):
                    health += f'  ·  id={sensor} saved {report["recorded"]}, dropped {report["recording_dropped"]}'
                    if report['recording_error']:
                        health += f' ({report["recording_error"]})'
            self.health.setText(health)
        if error:
            self.health.setText(error)
        if self.worker and not self.worker.is_alive():
            self.worker.join()
            self.worker = None
            self.start.setEnabled(not self.closing)
            self.start.setText('Start receiving')
        if self.drain and not self.drain.is_alive():
            self.drain.join()
            self.drain = None
            self.record.setEnabled(not self.closing)
        if self.closing and not (self.worker or self.drain):
            self.close()

    def closeEvent(self, event):
        self.closing = True
        if self.record.isChecked():
            self.record.setChecked(False)
        if self.worker or self.drain:
            if self.stop:
                self.stop.set()
            self.start.setEnabled(False)
            event.ignore()
        else:
            self.timer.stop()
            event.accept()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument('--live', action='store_true')
    modes.add_argument('--playback', type=Path, metavar='RECORDING')
    endpoints(parser)
    args = parser.parse_args()
    source = None
    if args.playback:
        if (args.playback / 'metadata.json').is_file():
            legacy = load_e2(args.playback)
            source = iter((Frame(**vars(legacy), sensor=LEGACY_SENSOR, version=1),))
        else:
            source = playback(args.playback)
    application = QApplication([sys.argv[0]])
    window = Viewer((args.bind, args.port), (args.board, args.board_port), source)
    window.show()
    return application.exec_()


if __name__ == '__main__':
    sys.exit(main())
