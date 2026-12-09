"""在 Zero 3W 上通过实际运行的 microduck-gamepad.service 验证本机接口。"""
import socket
import time
import unittest


SOCKET_PATH = "/run/microduck/gamepad/state.sock"
FAST_SOCKET_PATH = "/run/microduck/gamepad/state-1khz.sock"
CONTROL_PATH = "/run/microduck/gamepad/control.sock"
STATES = {"waiting_bluetooth", "needs_pairing", "connecting", "waiting_input", "online"}
AXES = {"lx": (-1, 1), "ly": (-1, 1), "rx": (-1, 1), "ry": (-1, 1),
        "lt": (0, 1), "rt": (0, 1), "dx": (-1, 1), "dy": (-1, 1)}


class GamepadSocketTest(unittest.TestCase):
    def subscribe(self, path=SOCKET_PATH):
        client = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        self.addCleanup(client.close)
        client.settimeout(0.5)
        client.connect(path)
        return client

    def receive(self, client):
        packet = client.recv(4096)
        self.assertTrue(packet.endswith(b"\n"), packet)
        frame = dict(field.split("=", 1) for field in packet.decode().split())
        self.assertTrue(0 <= time.monotonic_ns() - int(frame["time_ns"]) <= 200_000_000)
        return frame

    def test_initial_snapshot_and_value_ranges(self):
        frame = self.receive(self.subscribe())
        self.assertEqual(set(frame), set(AXES) | {
            "state", "online", "paired", "trusted", "connected", "event",
            "error", "time_ns", "buttons",
        })
        self.assertIn(frame["state"], STATES)
        self.assertEqual(frame["online"], "1" if frame["state"] == "online" else "0")
        for field in ("paired", "trusted", "connected"):
            self.assertIn(int(frame[field]), (-1, 0, 1))
        for axis, (low, high) in AXES.items():
            self.assertTrue(low <= float(frame[axis]) <= high, (axis, frame[axis]))
        self.assertTrue(0 <= int(frame["buttons"]) < (1 << 11))
        if frame["online"] == "1":
            self.assertEqual(frame["connected"], "1")
            self.assertTrue(frame["event"].startswith("event"))
        else:
            self.assertTrue(all(float(frame[axis]) == 0 for axis in AXES))
            self.assertEqual(frame["buttons"], "0")

    def test_heartbeats_continue_without_input(self):
        client = self.subscribe()
        previous = self.receive(client)
        for _ in range(12):
            current = self.receive(client)
            self.assertGreater(int(current["time_ns"]), int(previous["time_ns"]))
            previous = current

    def test_high_rate_stream_keeps_input_and_publish_timestamps(self):
        client = self.subscribe(FAST_SOCKET_PATH)
        frames = [self.receive(client) for _ in range(120)]
        times = [int(frame["time_ns"]) for frame in frames]
        sequences = [int(frame["input_seq"]) for frame in frames]
        self.assertEqual(sequences, sorted(sequences))
        self.assertGreater(times[-1], times[0])
        self.assertLess(times[-1] - times[0], 300_000_000)
        for frame, published_at in zip(frames, times):  # noqa: B905  # One timestamp is derived from each frame above.
            self.assertTrue(0 <= int(frame["input_time_ns"]) <= published_at)
            if frame["online"] == "0":
                self.assertEqual(frame["input_time_ns"], "0")

    def test_invalid_rumble_commands_receive_error(self):
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as control:
            control.settimeout(0.5)
            control.bind("")
            control.connect(CONTROL_PATH)
            for command in (b"rumble 101 0 0 0 200", b"rumble 30 0 0 0 11",
                            b"rumble 30 0 0 0 0", b"rumble 0 0 0 0 9990", b"x" * 128):
                control.send(command)
                self.assertEqual(control.recv(256), b"error=invalid_command\n")

    def test_trigger_only_rumble_reports_unsupported(self):
        if self.receive(self.subscribe())["online"] != "1":
            self.skipTest("等待蓝牙手柄上线")
        with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as control:
            control.settimeout(0.5)
            control.bind("")
            control.connect(CONTROL_PATH)
            control.send(b"rumble 0 0 95 95 400")
            self.assertEqual(control.recv(256), b"error=trigger_rumble_unsupported\n")

    def test_slow_subscriber_is_closed_without_blocking_others(self):
        slow = self.subscribe()
        fast = self.subscribe()
        deadline = time.monotonic() + 1
        while time.monotonic() < deadline:
            self.receive(fast)
        # 慢订阅者接完已在内核缓冲区里的少量帧之后，应收到 EOF。
        for _ in range(32):
            if not slow.recv(4096):
                break
        else:
            self.fail("服务未断开慢订阅者")
        self.receive(fast)


if __name__ == "__main__":
    unittest.main(verbosity=2)
