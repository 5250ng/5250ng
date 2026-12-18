"""Offline video integration coverage with a synthetic TN5250 capture."""

import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest


BINARY = os.path.abspath(sys.argv.pop(1))


def tcp_packet(server, port, sequence, flags, payload=b""):
    source, destination = bytes((127, 0, 0, 2)), bytes((127, 0, 0, 1))
    src_port, dst_port = 23, port
    if not server:
        source, destination = destination, source
        src_port, dst_port = dst_port, src_port
    ip = struct.pack(">BBHHHBBH4s4s", 0x45, 0, 40 + len(payload), 0, 0,
                     64, 6, 0, source, destination)
    tcp = struct.pack(">HHIIBBHHH", src_port, dst_port, sequence, 0, 0x50, flags, 0, 0, 0)
    return ip + tcp + payload


def screen(text):
    display = bytes.fromhex("044004110000") + text.encode("cp037")
    header = struct.pack(">H", len(display) + 10) + bytes.fromhex("12a0000004000003")
    return header + display + bytes.fromhex("ffef")


def write_capture(path, second_timestamp=32123456):
    records = [
        (1000000, tcp_packet(False, 54321, 100, 0x02)),
        (1000100, tcp_packet(True, 54321, 100, 0x12)),
        (1100000, tcp_packet(False, 54321, 101, 0x18,
                             b"\xff\xfa\x18\x00IBM-3477-FC\xff\xf0"
                             b"\xff\xfa\x27\x00\x03CODEPAGE\x01500\xff\xf0")),
    ]
    first = screen("FIRST SCREEN")
    second = screen("SECOND SCREEN")
    records.extend([
        (2000000, tcp_packet(True, 54321, 101, 0x18, first)),
        (second_timestamp, tcp_packet(True, 54321, 101 + len(first), 0x18, second)),
    ])
    capture = bytearray(struct.pack("<IHHIIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 101))
    for timestamp, packet in records:
        seconds, fraction = divmod(timestamp, 1000000)
        capture.extend(struct.pack("<IIII", seconds, fraction, len(packet), len(packet)))
        capture.extend(packet)
    capture.extend(b"\x00\x00")  # Truncated record header following the complete stream.
    path.write_bytes(capture)


class PcapVideoCliTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.env = os.environ.copy()
        for key in ("DISPLAY", "WAYLAND_DISPLAY", "QT_QPA_PLATFORM"):
            self.env.pop(key, None)
        self.env["XDG_CONFIG_HOME"] = temporary.name
        self.env["XDG_DATA_HOME"] = temporary.name
        self.ffmpeg = shutil.which("ffmpeg")

    def render(self, capture, target, *options):
        return subprocess.run(
            [BINARY, "--render-pcap", str(capture), "--output", str(target), *options],
            env=self.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            text=True, timeout=15,
        )

    def require_encoder(self, encoder):
        if not self.ffmpeg:
            self.skipTest("FFmpeg is not installed")
        encoders = subprocess.run([self.ffmpeg, "-hide_banner", "-encoders"],
                                  capture_output=True, text=True, timeout=5, check=True)
        if encoder not in encoders.stdout:
            self.skipTest(f"FFmpeg is missing {encoder}")

    def check_frame_times(self, target, interval):
        decoded = subprocess.run(
            [self.ffmpeg, "-hide_banner", "-i", str(target), "-vf", "showinfo",
             "-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt", "rgba", "pipe:1"],
            capture_output=True, timeout=10,
        )
        log = decoded.stderr.decode(errors="replace")
        self.assertEqual(decoded.returncode, 0, log)
        time_base = re.search(r"config in time_base:\s*(\d+)/(\d+)", log)
        self.assertIsNotNone(time_base, log)
        numerator, denominator = map(int, time_base.groups())
        frames = re.findall(r"n:\s*\d+\s+pts:\s*(\d+).*?s:(\d+x\d+)", log)
        self.assertEqual(len(frames), 3, log)
        self.assertTrue(all(size == "320x200" for _, size in frames))
        times = [int(pts) * numerator / denominator for pts, _ in frames]
        self.assertEqual(times[0], 0)
        self.assertAlmostEqual(times[1], interval, places=6)
        self.assertGreater(times[2], interval)

        frame_size = 320 * 200 * 4
        self.assertEqual(len(decoded.stdout), 3 * frame_size)
        first, second, final = (decoded.stdout[offset:offset + frame_size]
                                for offset in range(0, len(decoded.stdout), frame_size))
        different = sum(abs(a - b) for a, b in zip(first, second))
        repeated = sum(abs(a - b) for a, b in zip(second, final))
        self.assertGreater(different, 1000, "The first and second screens must both be encoded")
        self.assertLess(repeated, different / 4, "The output holds the last screen")

    def test_mp4_preserves_capture_timing_and_reports_truncation(self):
        self.require_encoder("libx264")
        capture = self.directory / "session.pcap"
        target = self.directory / "rendered.mp4"
        write_capture(capture)
        result = self.render(capture, target, "--width", "320", "--height", "200", "--theme", "amber_phosphor")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(str(target), result.stdout)
        self.assertIn("Rendering 100%", result.stdout)
        self.assertIn("truncated", result.stderr)
        self.check_frame_times(target, 30.123456)

    def test_webm_can_cap_an_idle_interval(self):
        self.require_encoder("libvpx-vp9")
        capture = self.directory / "session.pcap"
        target = self.directory / "rendered.webm"
        write_capture(capture)
        result = self.render(capture, target, "--width", "320", "--height", "200", "--max-idle", "0.5")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.check_frame_times(target, 0.5)

    def test_invalid_capture_preserves_destination_and_removes_partial_output(self):
        self.require_encoder("libx264")
        capture = self.directory / "broken.pcap"
        target = self.directory / "previous.mp4"
        capture.write_bytes(b"not a capture")
        target.write_bytes(b"previous output")
        result = self.render(capture, target)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(str(capture), result.stderr)
        self.assertEqual(target.read_bytes(), b"previous output")
        self.assertEqual(sorted(file.name for file in self.directory.iterdir() if file.is_file()),
                         ["broken.pcap", "previous.mp4"])

    def test_video_destination_cannot_replace_the_capture(self):
        self.require_encoder("libx264")
        capture = self.directory / "session.mp4"
        write_capture(capture)
        original = capture.read_bytes()
        result = self.render(capture, capture)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("source capture", result.stderr)
        self.assertEqual(capture.read_bytes(), original)

    def test_extreme_timestamps_return_an_error_or_render_with_an_idle_cap(self):
        self.require_encoder("libx264")
        capture = self.directory / "extreme.pcap"
        target = self.directory / "rendered.mp4"
        write_capture(capture, second_timestamp=4_000_000_000 * 1_000_000)
        result = self.render(capture, target)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("shorter maximum idle", result.stderr)
        self.assertFalse(target.exists())

        result = self.render(capture, target, "--width", "320", "--height", "200", "--max-idle", "0.5")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.check_frame_times(target, 0.5)


if __name__ == "__main__":
    unittest.main()
