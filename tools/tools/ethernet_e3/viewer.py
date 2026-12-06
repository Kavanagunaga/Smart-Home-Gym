"""Qt live viewer with two renderings of one original 54×42 depth frame."""
import argparse
from datetime import datetime
import json
from pathlib import Path
import sys
import threading
import time
import zlib

import numpy as np
from PyQt5.QtCore import QRectF, Qt, QTimer
from PyQt5.QtGui import QColor, QImage, QPainter
from PyQt5.QtWidgets import (
    QApplication, QCheckBox, QComboBox, QFileDialog, QHBoxLayout, QLabel,
    QMainWindow, QPushButton, QSlider, QVBoxLayout, QWidget,
)

from .protocol import FRAME_BYTES, HEIGHT, WIDTH, Frame
from .receiver import BOARD, HOST, Receiver, Recorder


def palette(styled):
    # Fixed sequential palettes. Color position is linear in millimetres.
    knots = ([(215, 20, 26), (245, 110, 32), (247, 224, 67), (35, 158, 94)] if styled else
             [(68, 1, 84), (59, 82, 139), (33, 145, 140), (94, 201, 98), (253, 231, 37)])
    xx = np.linspace(0, 255, len(knots))
    return np.stack([np.interp(np.arange(256), xx, rgb) for rgb in zip(*knots)], axis=1).astype('u1')


PALETTES = palette(False), palette(True)


def valid(depth):
    return np.isfinite(depth) & (depth > 0) & (depth < 12000)


def render(depth, low, high, styled, invalid_mask):
    good = valid(depth)
    index = np.zeros(depth.shape, dtype='u1')
    index[good] = np.clip((depth[good]-low) * (255 / (high-low)), 0, 255).astype('u1')
    rgb = PALETTES[styled][index]
    rgb[~good] = (0, 0, 0) if styled else ((235, 102, 180) if invalid_mask else (83, 86, 91))
    height, width = depth.shape
    return QImage(rgb.data, width, height, rgb.strides[0], QImage.Format_RGB888).copy()


def invalid_overlay(depth):
    pixels = np.zeros(depth.shape + (4,), dtype='u1')
    pixels[~valid(depth), 3] = 255
    return QImage(pixels.data, WIDTH, HEIGHT, pixels.strides[0], QImage.Format_RGBA8888).copy()


def load_e2(directory):
    directory = Path(directory)
    metadata = json.loads((directory / 'metadata.json').read_text())
    raw = (directory / 'depth_zf32le.bin').read_bytes()
    depth = np.load(directory / 'depth.npy', allow_pickle=False)
    crc = zlib.crc32(raw)
    if (len(raw) != FRAME_BYTES or depth.shape != (HEIGHT, WIDTH) or depth.dtype != np.dtype('<f4') or
        depth.tobytes() != raw or crc != int(metadata['frame_crc32'], 16) or
        (metadata['width'], metadata['height'], metadata['units']) != (WIDTH, HEIGHT, 'mm')):
        raise ValueError('E2 capture shape, raw bytes, units or CRC mismatch')
    return Frame(metadata['session_id'], 1, metadata['frame_id'], metadata['timestamp_us'], crc, raw, 0)


class DepthView(QWidget):
    def __init__(self, styled):
        super().__init__()
        self.styled = styled
        self.smooth = False
        self.frame = self.depth = self.image = self.black = None
        self.low, self.high = 300, 3000
        self.setMouseTracking(True)
        self.setMinimumSize(300, 260)
        self.bar = render(np.linspace(1, 256, 256, dtype='f4').reshape(1, -1), 1, 256, styled, False)

    def plot(self):
        scale = min((self.width()-28) / WIDTH, (self.height()-78) / HEIGHT)
        return QRectF((self.width()-scale*WIDTH)/2, 33, scale*WIDTH, scale*HEIGHT)

    def paintEvent(self, _event):
        painter = QPainter(self)
        painter.fillRect(self.rect(), QColor('#19212b'))
        painter.setPen(QColor('#f0f4f7'))
        label = 'Presentation · 54 × 42 source' if self.styled else 'Measured depth · 54 × 42'
        if self.styled and self.smooth:
            label += ' · interpolated display'
        painter.drawText(14, 22, label)
        plot = self.plot()
        if self.image is not None:
            painter.setRenderHint(QPainter.SmoothPixmapTransform, self.smooth)
            painter.drawImage(plot, self.image)
            if self.styled and self.smooth:
                painter.setRenderHint(QPainter.SmoothPixmapTransform, False)
                painter.drawImage(plot, self.black)
        else:
            painter.drawText(plot, Qt.AlignCenter, 'Waiting for depth')
        bar_y = plot.bottom() + 8
        painter.drawImage(QRectF(plot.x(), bar_y, plot.width(), 9), self.bar)
        labels = QRectF(plot.x(), bar_y + 10, plot.width(), 20)
        painter.drawText(labels, Qt.AlignLeft, f'{self.low} mm')
        painter.drawText(labels, Qt.AlignRight, f'{self.high} mm')

    def mouseMoveEvent(self, event):
        plot = self.plot()
        if self.depth is not None and plot.contains(event.localPos()):
            x = min(WIDTH-1, int((event.x()-plot.x()) * WIDTH / plot.width()))
            y = min(HEIGHT-1, int((event.y()-plot.y()) * HEIGHT / plot.height()))
            sample = self.depth[y, x]
            distance = f'{sample:.1f} mm' if valid(sample) else f'invalid ({sample:g})'
            self.setToolTip(f'Frame {self.frame.frame_id} · ({x}, {y}) · {distance}')
        else:
            self.setToolTip('')


class Viewer(QMainWindow):
    def __init__(self, *, synthetic=False, playback=None, live=False, bind=HOST, board=BOARD):
        super().__init__()
        self.bind, self.board, self.live = bind, board, live
        self.setWindowTitle('VL53L9CX Depth — ' + ('Synthetic' if synthetic else 'Saved E2 capture' if playback else 'Live E3'))
        self.lock = threading.Lock()
        self.latest = self.active = self.stats = self.worker = self.stop = None
        self.recorder = self.draining = self.disk_worker = None
        self.worker_error = None
        self.close_requested = False

        body = QWidget()
        self.setCentralWidget(body)
        layout = QVBoxLayout(body)
        controls = QHBoxLayout()
        layout.addLayout(controls)
        self.start = QPushButton('Start receiving')
        self.start.setEnabled(live)
        self.start.clicked.connect(self.toggle_receive)
        self.record = QPushButton('Record original ZF32')
        self.record.toggled.connect(self.toggle_record)
        self.record.setCheckable(True)
        self.record.setEnabled(live)
        screenshot = QPushButton('Save PNG')
        screenshot.clicked.connect(self.screenshot)
        self.mode = QComboBox()
        self.mode.addItems(['Side by side', 'Measured depth'])
        self.smooth = QCheckBox('Interpolate presentation')
        self.mask = QCheckBox('Highlight invalid')
        self.mask.setChecked(True)
        for widget in (self.start, self.mode, self.smooth, self.mask, self.record, screenshot):
            controls.addWidget(widget)

        ranges = QHBoxLayout()
        layout.addLayout(ranges)
        self.sliders = []
        for name, value in [('Minimum', 300), ('Maximum', 3000)]:
            ranges.addWidget(QLabel(name))
            slider = QSlider(Qt.Horizontal)
            slider.setRange(0, 12000)
            slider.setValue(value)
            self.sliders.append(slider)
            ranges.addWidget(slider)
            slider.valueChanged.connect(self.redraw)
        plots = QHBoxLayout()
        layout.addLayout(plots, 1)
        self.left, self.right = DepthView(False), DepthView(True)
        plots.addWidget(self.left)
        plots.addWidget(self.right)
        self.mode.currentIndexChanged.connect(lambda index: self.right.setVisible(index == 0))
        self.smooth.toggled.connect(self.redraw)
        self.mask.toggled.connect(self.redraw)
        self.measurement, self.health = QLabel(), QLabel()
        self.health.setWordWrap(True)
        layout.addWidget(self.measurement)
        layout.addWidget(self.health)
        self.resize(1100, 610)
        self.timer = QTimer(self)
        self.timer.timeout.connect(self.tick)
        self.timer.start(30)
        if playback:
            self.display(playback)
        if synthetic:
            self.synthetic_timer = QTimer(self)
            self.synthetic_timer.timeout.connect(self.synthetic_frame)
            self.synthetic_timer.start(33)

    def display(self, frame):
        self.active = frame
        depth = np.frombuffer(frame.raw, dtype='<f4').reshape(HEIGHT, WIDTH)
        self.left.frame = self.right.frame = frame
        self.left.depth = self.right.depth = depth
        roi = depth[HEIGHT//2-1:HEIGHT//2+2, WIDTH//2-1:WIDTH//2+2]
        usable = roi[valid(roi)]
        middle = depth[HEIGHT//2, WIDTH//2]
        center = f'{middle:.1f} mm' if valid(middle) else 'invalid'
        average = f'{usable.mean():.1f} mm' if usable.size else 'invalid'
        self.measurement.setText(f'Frame {frame.frame_id} · center (27, 21) {center} · ROI {average} '
                                 f'({usable.size}/9) · valid {np.count_nonzero(valid(depth))}/{depth.size}')
        self.redraw()

    def redraw(self):
        sender = self.sender()
        low, high = (slider.value() for slider in self.sliders)
        if low >= high:
            changed = self.sliders[0] if sender is self.sliders[0] else self.sliders[1]
            changed.blockSignals(True)
            changed.setValue(high-1 if changed is self.sliders[0] else low+1)
            changed.blockSignals(False)
            low, high = (slider.value() for slider in self.sliders)
            if low >= high:  # Upper or lower limit reached.
                low, high = min(low, 11999), max(high, 1)
        self.right.smooth = self.smooth.isChecked()
        for view in (self.left, self.right):
            view.low, view.high = low, high
            if view.depth is not None:
                view.image = render(view.depth, low, high, view.styled, self.mask.isChecked())
                if view.smooth:
                    view.black = invalid_overlay(view.depth)
            view.update()

    def synthetic_frame(self):
        frame_id = self.active.frame_id+1 if self.active else 1
        x, y = np.meshgrid(np.arange(WIDTH), np.arange(HEIGHT))
        depth = (900 + y*30 + 380*np.sin((x+frame_id)/12)).astype('<f4')
        depth[:6, :6] = 12000
        raw = depth.tobytes()
        self.display(Frame(1, frame_id, frame_id, frame_id*33000, zlib.crc32(raw), raw, 0))

    def frame_received(self, frame):
        with self.lock:
            if self.latest is None or frame.sequence > self.latest.sequence:
                self.latest = frame
            if self.recorder:
                self.recorder.offer(frame)

    def stats_received(self, stats):
        with self.lock:
            self.stats = stats

    def receive(self):
        try:
            Receiver(self.bind, self.board, self.frame_received, self.stats_received).run(self.stop)
        except (OSError, ValueError) as exc:
            with self.lock:
                self.worker_error = str(exc)

    def toggle_receive(self):
        if self.worker and self.worker.is_alive():
            self.stop.set()
            self.start.setEnabled(False)
            self.start.setText('Stopping…')
            return
        with self.lock:
            self.latest = self.stats = self.worker_error = None
        self.active = None
        self.stop = threading.Event()
        self.worker = threading.Thread(target=self.receive, name='e3-udp')
        self.worker.start()
        self.start.setText('Stop receiving')

    def toggle_record(self, enabled):
        if enabled:
            directory = QFileDialog.getExistingDirectory(self, 'Choose parent directory')
            if directory:
                try:
                    stamp = datetime.now().strftime('%Y%m%d_%H%M%S_%f')
                    recorder = Recorder(Path(directory) / f'e3_depth_{stamp}')
                except OSError as exc:
                    self.statusBar().showMessage(str(exc), 7000)
                else:
                    with self.lock:
                        self.recorder = recorder
                    return
            self.record.setChecked(False)
        else:
            with self.lock:
                recorder, self.recorder = self.recorder, None
            if recorder:
                self.draining = recorder
                self.disk_worker = threading.Thread(target=recorder.close, name='e3-drain')
                self.disk_worker.start()
                self.record.setEnabled(False)

    def screenshot(self):
        file, _ = QFileDialog.getSaveFileName(self, 'Save viewer PNG', 'vl53l9_depth.png', 'PNG (*.png)')
        if file and not self.grab().save(file, 'PNG'):
            self.statusBar().showMessage('Could not save PNG', 7000)

    def tick(self):
        with self.lock:
            latest, stats, error = self.latest, self.stats, self.worker_error
            recorder = self.recorder or self.draining
        if latest is not None and latest is not self.active:
            self.display(latest)
        if stats:
            board = stats['board']
            line = (f'{stats["fps"]:.1f} fps · UDP {stats["udp_mbps"]:.2f} Mb/s · '
                    f'Missing {stats["missing"]} · CRC rejects {stats["crc_rejections"]} · '
                    f'Relative delay {stats["relative_delay_ms"]} ms')
            if board:
                line += (f' · Sensor gaps {board["sensor_missing"]} · Queue drops {board["queue_dropped"]}'
                         f' · ETH IRQ errors {board["irq_errors"]} · Service gap {board["gap_max_us"]} µs')
            if recorder:
                recording = recorder.statistics()
                line += f' · Saved {recording["recorded"]} · Recording drops {recording["recording_dropped"]}'
                if recording['recording_error']:
                    line += f' · {recording["recording_error"]}'
            self.health.setText(line)
        if self.worker and not self.worker.is_alive():
            self.worker.join()
            self.worker = None
            self.start.setEnabled(self.live)
            self.start.setText('Start receiving')
        if error:
            self.health.setText(error)
        if self.disk_worker and not self.disk_worker.is_alive():
            self.disk_worker.join()
            self.disk_worker = self.draining = None
            self.record.setEnabled(self.live)
        if self.close_requested and not (self.worker or self.disk_worker):
            self.close()

    def closeEvent(self, event):
        if self.record.isChecked():
            self.record.setChecked(False)
        if self.worker or self.disk_worker:
            self.close_requested = True
            if self.stop:
                self.stop.set()
            self.start.setEnabled(False)
            self.record.setEnabled(False)
            event.ignore()
        else:
            self.timer.stop()
            if hasattr(self, 'synthetic_timer'):
                self.synthetic_timer.stop()
            event.accept()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group(required=True)
    modes.add_argument('--live', action='store_true', help='use after manual headless E3A validation')
    modes.add_argument('--synthetic', action='store_true')
    modes.add_argument('--playback', type=Path, metavar='E2_CAPTURE')
    parser.add_argument('--bind', default=HOST[0])
    parser.add_argument('--port', type=int, default=HOST[1])
    parser.add_argument('--board', default=BOARD[0])
    parser.add_argument('--board-port', type=int, default=BOARD[1])
    args = parser.parse_args()
    if not all(0 < port <= 65535 for port in (args.port, args.board_port)):
        parser.error('ports must be in 1..65535')
    try:
        playback = load_e2(args.playback) if args.playback else None
    except (OSError, ValueError, KeyError) as exc:
        parser.error(str(exc))
    application = QApplication([sys.argv[0]])
    window = Viewer(synthetic=args.synthetic, playback=playback, live=args.live,
                    bind=(args.bind, args.port), board=(args.board, args.board_port))
    window.show()
    return application.exec_()


if __name__ == '__main__':
    raise SystemExit(main())
