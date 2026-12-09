import binascii
import fcntl
import os
import select
import struct
import subprocess
import sys
import tempfile
import time
import tty
import zlib
from pathlib import Path


TARGET = 0x32554D49
PAGE = 1024
TCGETS2 = 0x802C542A  # Linux termios2 on x86-64 and arm64


def frame(kind, seq, payload):
    body = struct.pack("<BBI", kind, len(payload), seq) + payload
    return b"\xa5\x5a" + body + struct.pack("<H", binascii.crc_hqx(body, 0xffff))


class BootPeer:
    def __init__(self, image, scenario):
        self.image = image
        self.crc = zlib.crc32(image)
        self.scenario = scenario
        self.loader = False
        self.app_baud = 3000000
        self.active = (64, 0x12345678)
        self.stage = (0, 0)
        self.download = bytearray()
        self.committed = len(self.download)
        self.begin_offsets = []
        self.entered = False
        self.dropped_data = False

    def reply(self, kind, seq, request, baud):
        op = request[0]
        if not self.loader:
            if kind != 0x10 or baud != self.app_baud:
                return b""
            if op == 0x0D:
                assert len(request) == 1
                if self.scenario == "legacy":
                    return frame(0x11, seq, b"\x0d\x08")
                size, crc = self.active
                if self.scenario == "wrong-running-crc" and self.entered:
                    crc ^= 1
                return frame(0x11, seq, b"\x0d\x00" + struct.pack("<III", TARGET, size, crc))
            assert request == b"\x0cIULB"
            self.loader = self.entered = True
            if self.scenario == "enter-timeout":
                return b""
            return frame(0x11, seq, b"\x0c\x00")

        if kind != 0x20 or baud != 115200:
            return b""
        if op == 2:
            assert request[1:] == struct.pack("<III", TARGET, len(self.image), self.crc)
            self.stage = (len(self.image), self.crc)
            del self.download[self.committed:]
            self.begin_offsets.append(self.committed)
        elif op == 3:
            offset, = struct.unpack_from("<I", request, 1)
            block = request[5:]
            assert offset == len(self.download)
            assert 0 < len(block) <= 128 and offset % PAGE + len(block) <= PAGE
            assert block == self.image[offset:offset + len(block)]
            self.download.extend(block)
            if len(self.download) % PAGE == 0 or len(self.download) == len(self.image):
                self.committed = len(self.download)
            if self.scenario == "data-timeout" and offset == PAGE and not self.dropped_data:
                self.dropped_data = True
                return b""
        elif op == 4:
            assert len(request) == 1 and self.download == self.image
            self.active = self.stage
        elif op == 5:
            assert len(request) == 1 and self.active == self.stage
            self.loader = False
            self.app_baud = 1000000  # The saved speed can differ from the pre-reset speed.
            if self.scenario == "run-timeout":
                return b""
        else:
            assert request == b"\x01"
        state = struct.pack("<6I", TARGET, *self.stage, len(self.download), *self.active)
        return frame(0x21, seq, bytes([op, 0]) + state)


def exercise(executable, firmware, peer, query=False):
    master, slave = os.openpty()
    try:
        tty.setraw(slave)
        if peer.scenario == "locked":
            fcntl.flock(slave, fcntl.LOCK_EX | fcntl.LOCK_NB)
        command = [executable, "--device", os.ttyname(slave), "--baud", "3000000"]
        command.extend(["firmware"] if query else ["flash", str(firmware)])
        with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as process:
            try:
                pending = b""
                deadline = time.monotonic() + 8
                while process.poll() is None:
                    assert time.monotonic() < deadline, peer.scenario
                    if not select.select([master], [], [], 0.02)[0]:
                        continue
                    pending += os.read(master, 4096)
                    while len(pending) >= 4 and len(pending) >= pending[3] + 10:
                        size = pending[3] + 10
                        packet, pending = pending[:size], pending[size:]
                        kind, _, seq = struct.unpack_from("<BBI", packet, 2)
                        request = packet[8:-2]
                        assert packet == frame(kind, seq, request)
                        baud, _ = struct.unpack_from("=II", fcntl.ioctl(slave, TCGETS2, bytes(44)), 36)
                        reply = peer.reply(kind, seq, request, baud)
                        if reply:
                            os.write(master, reply)
                output, error = process.communicate()
                return process.returncode, output, error
            finally:
                if process.poll() is None:
                    process.kill()
    finally:
        os.close(master)
        os.close(slave)


def main(executable):
    image = bytearray(i % 251 for i in range(2503))
    crc = zlib.crc32(image)
    package = struct.pack("<III", TARGET, len(image), crc) + image
    with tempfile.TemporaryDirectory() as directory:
        firmware = Path(directory) / "test.imu"
        firmware.write_bytes(package)
        peer = BootPeer(image, "normal")
        code, output, error = exercise(executable, firmware, peer, query=True)
        assert code == 0 and "size=64 crc32=12345678" in output, error
        code, output, error = exercise(executable, firmware, peer)
        assert code == 0 and f"size={len(image)} crc32={crc:08x}" in output, error
        assert peer.begin_offsets == [0]

        peer = BootPeer(image, "data-timeout")
        code, _, error = exercise(executable, firmware, peer)
        assert code == 1 and "DATA" in error and peer.begin_offsets == [0], error
        assert peer.committed == PAGE
        code, output, error = exercise(executable, firmware, peer)
        assert code == 0 and peer.begin_offsets == [0, PAGE] and "verified" in output, error

        failures = [("enter-timeout", "enter"), ("run-timeout", "RUN"), ("legacy", "SWD"),
                    ("wrong-running-crc", "verify"), ("locked", "Resource temporarily unavailable")]
        for scenario, expected in failures:
            peer = BootPeer(image, scenario)
            code, output, error = exercise(executable, firmware, peer)
            assert code == 1 and "verified" not in output and expected in error, (output, error)
            if scenario in ("legacy", "locked", "enter-timeout"):
                assert not peer.begin_offsets
        code, _, error = exercise(executable, firmware, BootPeer(image, "legacy"), query=True)
        assert code == 1 and "SWD" in error, error

        firmware.write_bytes(package[:-1] + bytes([package[-1] ^ 1]))
        result = subprocess.run([executable, "--device", "/dev/missing-imu", "flash", str(firmware)],
                                capture_output=True, text=True, timeout=8, check=False)
        assert result.returncode == 1 and "CRC32" in result.stderr, result.stderr


if __name__ == "__main__":
    main(sys.argv[1])
