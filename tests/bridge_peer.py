"""In-memory MDB1 reference MCU for PTY/HTTP tests. No hardware access."""
import hashlib
import io
import json
import struct
import zipfile
import zlib
from imu_ota import TCGETS2, frame

__all__ = ["BridgePeer", "TCGETS2", "frame", "pose", "payload"]

BOARD, A, B = 0x3142444D, 0x08003000, 0x08011000
REV, VERSION, ACK = 0x12345678, 0x501, 0xC011F18A
RATES = [3000000, 2000000, 1000000, 6000000, 4000000, 921600, 460800, 115200]


def payload(seq):
    return struct.pack("<IBB10f", seq * 1000, 3, 10, 1, 0, 0, 0, 1.5, -2, 3, 0, 0, 1)


def pose(seq):
    return frame(1, seq, payload(seq))


class BridgePeer:
    def __init__(self):
        self.app_baud = 2000000
        self.active = (1024, 0x12345678)
        self.scenario = "normal"
        self.slot, self.gen, self.confirmed = A, 3, True
        self.loader = self.power = self.finished = False
        self.offset, self.token, self.seq = 0, 0, 0
        self.owner = self.last_command = self.retries = 0
        self.receipt = None
        self.group = b"".join(struct.pack("<BBBHhi", ((i // 5 + 1) << 4) | i, 1, 24, 4096, 0, i * 50)
                              for i in range(15))
        self.rate = 100
        self.download = bytearray()
        self.images = {}
        manifest = dict(board="MDB1", format=1, revision=f"{REV:08x}" * 5,
                        firmware="v0.5.1", compiler="gcc", images={})
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_STORED) as z:
            for key, addr in (("A", A), ("B", B)):
                v = bytearray(bytes(range(256)) * 224)
                struct.pack_into("<II", v, 0, 0x20011000, addr + 257)
                struct.pack_into("<4I", v, 28, BOARD, VERSION, REV, addr)
                manifest["images"][key] = dict(size=len(v), base=addr, sha256=hashlib.sha256(v).hexdigest())
                z.writestr(key + ".bin", v)
                self.images[addr] = v
            z.writestr("manifest.json", json.dumps(manifest))
        self.package = buf.getvalue()
        self.image = self.images[B]
        self.crc = zlib.crc32(self.image)

    def reply(self, kind, seq, data, baud):
        if self.loader:
            if kind != 0x20 or baud != 115200:
                return None
            target = B if self.slot == A else A
            op = data[0]
            if op == 2:
                _, board, addr, size, checksum = struct.unpack("<B4I", data)
                assert (board, addr, size, checksum) == (BOARD, target, 57344, zlib.crc32(self.images[target]))
                self.offset = 0
                self.finished = False
                self.download.clear()
            elif op == 3:
                assert struct.unpack_from("<I", data, 1)[0] == self.offset
                assert len(data) == 133
                self.download.extend(data[5:])
                self.offset += len(data) - 5
            elif op == 4:
                assert self.download == self.images[target]
                self.finished = True
            elif op == 5:
                assert self.finished
                self.loader = self.confirmed = False
                self.slot, self.gen = target, self.gen + 1
                self.active = len(self.download), zlib.crc32(self.download)
                self.app_baud = 3000000
            else:
                assert op == 1
            return frame(0x21, seq, struct.pack("<BB6I", op, 0, BOARD, self.slot,
                                                self.gen, self.offset, target, 57344))
        if self.app_baud != baud:
            return None
        ack = ACK if self.confirmed else 0xFFFFFFFF
        if kind == 2:
            assert data == b"MDB1"
            self.token = seq
            return frame(3, seq, struct.pack("<20I", BOARD, 0x10003, VERSION, REV, baud, 0, 2050000,
                                              self.slot, self.gen, ack, 1 | (2 * self.power), 8, *RATES))
        if kind == 0x10:
            op = data[0]
            if op == 1:
                status = struct.pack("<4I", 1, baud, self.rate, 10) + bytes(116)
            elif op == 8:
                status = struct.pack("<14I", 1, 0, 216000000, 6, 0, 112, 2000, 0, 0, 0, 123, 3, 0, 2000)
            elif op == 9:
                status = struct.pack("<I15f", 1, *([0] * 6), 1, 0, 0, 0, 1, 0, 0, 0, 1)
            else:
                assert op == 10
                size, crc = self.active
                crc ^= int(self.scenario == "wrong-running-crc")
                status = struct.pack("<6I", BOARD, self.slot, size, crc, self.gen, ack)
            return frame(0x11, seq, bytes([op, 0]) + status)
        if kind == 0x38:
            board, op, arg, zero, key = struct.unpack("<IBBHI", data)
            assert (board, zero, key) == (BOARD, 0, self.token)
            self.token = 0
            if op == 3:
                assert not self.power
                self.loader = True
            if op == 7:
                assert not self.confirmed and self.scenario == "normal"
                self.confirmed = True
            if op == 6:
                assert not arg
                self.power = False
            if op == 1:
                assert arg in (50, 100)
                self.rate = arg
            if op == 10:
                assert not self.power
                self.power = True
                self.owner = seq
            values = [BOARD, op, 0, self.rate, 2000] + [0] * 29
            values[10:12] = [1, 1]
            values[28:30] = [216000000, 1]
            ack_frame = frame(0x39, seq, struct.pack("<34I", *values))
            if op == 10:
                ack_frame += frame(0x34, 2, struct.pack("<IBB", 0xFFFFFF00, 1, 15) + self.group)
            return ack_frame
        if kind in (0x40, 0x42):
            board, owner, origin, count = struct.unpack_from("<IIIB", data)
            assert self.power and owner == self.owner and board == BOARD
            assert seq == self.last_command + 1 and len(data) == 13 * (1 + count)
            assert count == (15 if seq == 1 else 0)
            assert origin == (0xFFFFFF00 if seq == 1 else 186)
            for i in range(count):
                addr, torque, speed, q, kp, kd = struct.unpack_from("<Bhhihh", data, 13 + 13 * i)
                assert (addr, torque, speed, q, kp, kd) == (((i // 5 + 1) << 4) | i, 0, 0, i * 50, 15, 38)
            self.last_command = seq
            reply = struct.pack("<BIIIBB", 0, 0xFFFFFFE0, 0xFFFFFFF0, 186, 1, 15) + self.group
            if kind == 0x42:
                reply += payload(999) + struct.pack("<II", 999, 300)
            self.receipt = frame(kind + 1, seq, reply)
            return None if seq == 1 else self.receipt
        if kind == 0x44:
            assert seq == self.last_command and struct.unpack("<II", data) == (BOARD, self.owner)
            self.retries += 1
            return self.receipt
        if kind == 0x3A:
            self.seq += 1
            return frame(0x3B, seq, payload(self.seq) + struct.pack("<II", self.seq, 100))
        if kind == 0x3C:
            return frame(0x3D, seq, struct.pack("<42I", 1, *([0] * 10), self.power, *([0] * 30)))
        raise AssertionError((hex(kind), data))
