"""Standard-library E1 receiver tests; sockets use loopback only."""
import importlib.util
from pathlib import Path
import socket
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
RECEIVER = ROOT / "tools/ethernet_e1/udp_receiver.py"
spec = importlib.util.spec_from_file_location("e1_receiver", RECEIVER)
receiver = importlib.util.module_from_spec(spec)
spec.loader.exec_module(receiver)


class ReceiverTests(unittest.TestCase):
    def test_exact_payload(self):
        receiver.validate_datagram(b"VL53L9_ETH_TEST_V1", "192.168.77.2", "192.168.77.2")

    def test_no_trailing_nul_or_newline(self):
        for suffix in (b"\x00", b"\n", b"\r\n"):
            with self.subTest(suffix=suffix), self.assertRaises(ValueError):
                receiver.validate_datagram(receiver.TEST_PAYLOAD + suffix, "192.168.77.2", "192.168.77.2")

    def test_rejects_short_empty_and_wrong_data(self):
        for payload in (b"", receiver.TEST_PAYLOAD[:-1], b"not the requested payload"):
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                receiver.validate_datagram(payload, "192.168.77.2", "192.168.77.2")

    def test_rejects_unexpected_peer(self):
        with self.assertRaises(ValueError):
            receiver.validate_datagram(receiver.TEST_PAYLOAD, "192.168.77.3", "192.168.77.2")

    def test_loopback_exact_payload_and_ack(self):
        process = subprocess.Popen(
            [sys.executable, str(RECEIVER), "--bind", "127.0.0.1", "--port", "0",
             "--expect-source", "127.0.0.1", "--count", "1", "--timeout", "3"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            ready = process.stdout.readline()
            if "LISTEN" not in ready:
                self.fail("Receiver failed before binding: " + process.stderr.read())
            port = int(ready.split("port=")[1].split()[0])
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
                sender.bind(("127.0.0.1", 0))
                sender.settimeout(3)
                sender.sendto(b"bad", ("127.0.0.1", port))
                sender.sendto(receiver.TEST_PAYLOAD, ("127.0.0.1", port))
                ack, peer = sender.recvfrom(256)
                self.assertEqual(ack, receiver.ACK_PAYLOAD)
                self.assertEqual(peer[1], port)
            stdout, stderr = process.communicate(timeout=4)
            self.assertEqual(process.returncode, 0, stderr)
            self.assertIn("UDP OK count=1", stdout)
            self.assertIn("bytes=18", stdout)
            self.assertIn("REJECT", stderr)
        finally:
            if process.poll() is None:
                process.kill()
                process.communicate()
            process.stdout.close()
            process.stderr.close()


if __name__ == "__main__":
    unittest.main()
