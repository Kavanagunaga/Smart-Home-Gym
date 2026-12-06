from pathlib import Path
import gc
import os
import tempfile
import unittest
import weakref
import zlib

os.environ.setdefault('QT_QPA_PLATFORM', 'offscreen')
import numpy as np
from PyQt5.QtGui import QImage
from PyQt5.QtWidgets import QApplication

from tools.ethernet_e3.protocol import Frame
from tools.ethernet_e3.viewer import Viewer, load_e2, render


def samples():
    depth = np.linspace(500, 3000, 54*42, dtype='<f4').reshape(42, 54)
    depth.view('<u4')[0, :3] = [0x7fc01234, 0x80000000, 0x7f800000]
    return depth


class ViewerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.qt = QApplication.instance() or QApplication([])

    def test_display_does_not_mutate_invalid_bits(self):
        depth = samples()
        before = depth.tobytes()
        for mode in [False, True]:
            image = render(depth, 300, 3000, mode, True)
            self.assertEqual((image.width(), image.height()), (54, 42))
            if mode:
                self.assertEqual(image.pixelColor(0, 0).name(), '#000000')
            self.assertEqual(depth.tobytes(), before)

    def test_views_share_same_frame_and_scale(self):
        window = Viewer(synthetic=True)
        try:
            depth = samples()
            frame = Frame(1, 3, 42, 999000, zlib.crc32(depth.tobytes()), depth.tobytes(), 1000000000)
            window.display(frame)
            self.assertEqual(window.left.frame, window.right.frame)
            self.assertEqual(window.left.frame.frame_id, 42)
            self.assertEqual(window.left.depth.tobytes(), depth.tobytes())
            self.assertIn('Synthetic', window.windowTitle())
            self.assertFalse(window.left.smooth)
            window.smooth.setChecked(True)
            self.assertTrue(window.right.smooth)
            self.assertFalse(window.left.smooth)
            with tempfile.TemporaryDirectory() as temp:
                name = str(Path(temp)/'screen.png')
                window.resize(1050, 600)
                self.assertTrue(window.grab().save(name))
                self.assertFalse(QImage(name).isNull())
        finally:
            window.close()

    def test_original_e2_playback(self):
        directory = Path('captures/ethernet_e2/session_e5045f04_frame_0000000001')
        frame = load_e2(directory)
        self.assertEqual(frame.raw, (directory/'depth_zf32le.bin').read_bytes())
        window = Viewer(playback=frame)
        try:
            self.assertIn('Saved E2', window.windowTitle())
            self.assertEqual(window.left.frame.crc, frame.crc)
        finally:
            window.close()

    def test_render_releases_replaced_frames_and_images(self):
        window = Viewer(synthetic=True)
        try:
            window.synthetic_timer.stop()
            window.smooth.setChecked(True)
            window.synthetic_frame()
            old = [weakref.ref(window.active), weakref.ref(window.left.depth),
                   weakref.ref(window.left.image), weakref.ref(window.right.image)]
            for _ in range(200):
                window.synthetic_frame()
            gc.collect()
            self.assertTrue(all(ref() is None for ref in old))
            self.assertEqual(window.active.sequence, 201)
            self.assertIs(window.left.frame, window.right.frame)
            self.assertFalse(window.left.depth.flags.writeable)
        finally:
            window.close()
