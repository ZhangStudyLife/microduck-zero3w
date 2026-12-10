"""Exercise installed daemons as their service user in the Radxa rootfs."""
import binascii
import errno
import fcntl
from contextlib import ExitStack
import json
import os
from pathlib import Path
import pwd
import select
import socket
import struct
import subprocess
import tempfile
import sys
import threading
import time
import tty
from urllib.error import HTTPError
from urllib.request import ProxyHandler, Request, build_opener

from imu_ota import BootPeer, TARGET, TCGETS2

BASE = "http://127.0.0.1:8080"
local_http = build_opener(ProxyHandler({}))
DAEMONS = Path("/usr/libexec/microduck")


def start(stack, name, *args):
    process = subprocess.Popen([DAEMONS / name, *args])
    stack.callback(stop, process)
    return process


def stop(process):
    if process.poll() is None:
        process.kill()
    process.wait(timeout=3)


def seqpacket(module, channel):
    client = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    client.settimeout(5)
    client.connect(f"/run/microduck/{module}/{channel}.sock")
    return client


def wait_for_open(module):
    deadline = time.monotonic() + 5
    while True:
        try:
            with seqpacket(module, "state"):
                return
        except (FileNotFoundError, ConnectionRefusedError):
            if time.monotonic() >= deadline:
                raise
            time.sleep(0.025)


def camctl(*args, error=None):
    p = subprocess.run(["/usr/bin/camctl", *args], text=True, capture_output=True, timeout=6)
    if error:
        assert p.returncode and error in p.stderr, (p.stdout, p.stderr)
    else:
        assert p.returncode == 0, p.stderr
    return p.stdout


def check_camera(tmp):
    assert json.loads(camctl("status", "--json"))["fps"] == 17
    camctl("set", "--fps", "19")
    camctl("set", "--fps", "31", error="arguments")
    camctl("save")
    assert "fps=19" in Path("/etc/microduck/cam.conf").read_text().splitlines()
    camctl("snap", str(tmp / "image"), error="camctl:")
    status = json.loads(camctl("status", "--json"))
    assert status["state"] == "offline" and status["error"] != "-" and status["fps"] == 19, status
    assert not (tmp / "image").exists()
    # Each valid update publishes a state packet; this subscriber stops reading after its first.
    with seqpacket("cam", "state") as slow, socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as ctl:
        assert json.loads(slow.recv(4096))["fps"] == 19
        ctl.settimeout(2)
        ctl.bind("")
        ctl.connect("/run/microduck/cam/control.sock")
        poller = select.poll()
        poller.register(slow, select.POLLHUP)
        for _ in range(128):
            ctl.send(b"set fps=19")
            assert json.loads(ctl.recv(4096))["ok"]
            if poller.poll(0):
                break
        else:
            raise AssertionError("slow camera state subscriber stayed connected")
        while slow.recv(4096):
            pass
    assert json.loads(camctl("status", "--json"))["state"] == "idle"
    print("camctl status, set, save, invalid setting, missing sensor and slow subscriber passed", flush=True)


def frame(kind, seq, payload):
    body = struct.pack("<BBI", kind, len(payload), seq) + payload
    return b"\xa5\x5a" + body + struct.pack("<H", binascii.crc_hqx(body, 0xffff))


def pose(seq):
    return frame(1, seq, struct.pack("<IBB3f", seq * 1000, 1, 1, 1.5, -2, 3))


class SerialPeer:
    """A PTY running the IMU application and serial loader."""
    def __init__(self, path):
        self.master, self.slave = os.openpty()
        tty.setraw(self.slave)
        path.unlink(missing_ok=True)
        path.symlink_to(os.ttyname(self.slave))
        self.boot = BootPeer(bytes(range(256)) * 224, "normal")
        self.boot.app_baud = 2000000
        self.installing = threading.Event()
        self.slow_finish = True
        self.done = threading.Event()
        self.worker = threading.Thread(target=self.answer_queries)
        self.worker.start()

    def answer_queries(self):
        pending = b""
        while not self.done.is_set():
            if not select.select([self.master], [], [], 0.025)[0]:
                continue
            pending += os.read(self.master, 4096)
            while len(pending) >= 4 and len(pending) >= 10 + pending[3]:
                size = 10 + pending[3]
                request, pending = pending[:size], pending[size:]
                seq, = struct.unpack_from("<I", request, 4)
                kind, payload = request[2], request[8:-2]
                assert request == frame(kind, seq, payload)
                baud, = struct.unpack_from("=I", fcntl.ioctl(self.slave, TCGETS2, bytes(44)), 36)
                if not self.boot.loader and kind == 0x10 and payload == b"\x01":
                    if baud != self.boot.app_baud:
                        continue
                    status = struct.pack("<4I", 1, baud, 1000, 1) + bytes(116)
                    reply = frame(0x11, seq, b"\x01\x00" + status)
                else:
                    if self.slow_finish and self.boot.loader and kind == 0x20 and payload == b"\x04":
                        self.installing.set()
                        time.sleep(3)
                    reply = self.boot.reply(kind, seq, payload, baud)
                if reply:
                    os.write(self.master, reply)

    def close(self):
        self.done.set()
        self.worker.join()
        os.close(self.master)
        os.close(self.slave)


def state_until(sock, predicate, timeout=7):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        status = json.loads(sock.recv(4096))
        if predicate(status):
            return status
    raise AssertionError(status)


def check_imu(peer):
    with seqpacket("imu", "state") as regular, seqpacket("imu", "state-1khz") as fast:
        status = state_until(regular, lambda s: s["online"])
        assert status["status"]["rate"] == 1000
        bad = bytearray(pose(999))
        bad[-1] ^= 1
        os.write(peer.master, bad)
        begin = time.monotonic()
        previous_stamp = 0
        snapshots = []
        for seq in range(1, 241):
            wire = pose(seq)
            os.write(peer.master, wire)
            packet = fast.recv(512)
            stamp, = struct.unpack_from("<Q", packet)
            assert packet[8:] == wire and stamp > previous_stamp, (seq, packet.hex())
            previous_stamp = stamp
            while select.select([regular], [], [], 0)[0]:
                state = json.loads(regular.recv(4096))
                if state["valid"]:
                    assert state["euler"] == [1.5, -2, 3] and 0 < state["seq"] <= seq
                    snapshots.append(state["seq"])
            time.sleep(max(0, begin + seq / 1000 - time.monotonic()))
        elapsed = time.monotonic() - begin
        assert len(set(snapshots)) >= 4 and 70 <= len(snapshots) / elapsed <= 130, (snapshots, elapsed)
        print(f"IMU accepted 240 ordered fast packets, rejected bad CRC, "
              f"state {len(snapshots)/elapsed:.1f} Hz", flush=True)


def event_until(stream, predicate):
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        line = stream.readline()
        assert line, "SSE closed during daemon restart"
        if line.startswith(b"data: "):
            status = json.loads(line[6:])
            if predicate(status):
                return status
    raise AssertionError(status)


def imu_post(action, body=b"{}", mime="application/json", origin=BASE, expected=200):
    req = Request(BASE + "/api/imu/" + action, body, {"Origin": origin, "Content-Type": mime})
    try:
        response = local_http.open(req, timeout=2)
    except HTTPError as err:
        response = err
    with response:
        assert response.status == expected, (action, response.status, response.read())
        return json.load(response)


def check_flash(peer):
    running = imu_post("firmware")
    assert (running["size"], running["crc32"]) == peer.boot.active
    image = peer.boot.image
    package = struct.pack("<III", TARGET, len(image), peer.boot.crc) + image
    mime = "application/octet-stream"
    imu_post("flash", package, mime, origin="http://other.invalid", expected=403)
    imu_post("flash", package, expected=415)
    imu_post("flash", bytes(57357), mime, expected=400)
    assert imu_post("flash", bytes(len(package)), mime, expected=422)["error"] == "package"
    with local_http.open(BASE + "/api/events?module=imu", timeout=2) as events:
        event_until(events, lambda s: s["online"])
        assert imu_post("flash", package, mime)["ok"]
        assert peer.installing.wait(5)
        with seqpacket("imu", "state-1khz") as fast:
            os.write(peer.master, pose(450))
            assert not select.select([fast], [], [], 0.1)[0]
        assert imu_post("save", b'{"confirm":true}', expected=409)["error"] == "busy"
        assert imu_post("flash", package, mime, expected=409)["error"] == "busy"
        snapshot = event_until(events, lambda s: s.get("flash", {}).get("written") == len(image))
        assert snapshot["flash"]["stage"] == "flashing" and not snapshot["valid"]
        while snapshot["flash"]["stage"] == "flashing":
            snapshot = event_until(events, lambda s: True)
            assert "flash" in snapshot, snapshot
        assert snapshot["flash"]["stage"] == "verified"
        event_until(events, lambda s: s["online"])
        os.write(peer.master, pose(451))
        event_until(events, lambda s: s.get("valid") and s["seq"] == 451)
    running = imu_post("firmware")
    assert (running["size"], running["crc32"]) == (len(image), peer.boot.crc)

    peer.slow_finish = False
    peer.boot.scenario = "wrong-running-crc"
    with seqpacket("imu", "state") as state:
        assert imu_post("flash", package, mime)["ok"]
        fail = state_until(state, lambda s: s.get("flash", {}).get("stage") == "verify")
        assert fail["flash"]["result"] == -1 and fail["flash"]["errno"] == errno.EPROTO
        state_until(state, lambda s: s["online"])
    peer.boot.scenario = "normal"



def check_http():
    for path in ("/", "/static/view.css", "/static/view.js", "/static/scene.js"):
        with local_http.open(BASE + path, timeout=3) as reply:
            assert reply.status == 200 and reply.read(1)
    for origin, body, expected in (("http://other.invalid", b'{"fps":19}', 403), (BASE, b"{", 400)):
        req = Request(BASE + "/api/cam/set", body, {"Origin": origin, "Content-Type": "application/json"})
        try:
            local_http.open(req, timeout=3).close()
        except HTTPError as err:
            assert err.code == expected and not json.load(err)["ok"]
        else:
            raise AssertionError(f"expected HTTP {expected}")



def tof_control(runtime, command):
    with socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM) as client:
        client.settimeout(2)
        client.bind("")
        client.connect(str(runtime / "control.sock"))
        client.send(command.encode())
        return json.loads(client.recv(3200))


def tof_state(runtime, predicate):
    deadline = time.monotonic() + 4
    while time.monotonic() < deadline:
        state = tof_control(runtime, "status")["status"]
        if predicate(state):
            return state
        time.sleep(0.015)
    raise AssertionError(f"unexpected ToF state: {state}")


def check_tof(config, cli=Path("/usr/bin/tofctl"), runtime=Path("/run/microduck/tof")):
    def ctl(*args, error=None):
        p = subprocess.run([sys.executable, cli, *args], env={**os.environ, "RUNTIME_DIRECTORY": str(runtime)},
                           text=True, capture_output=True, timeout=4)
        if error:
            assert p.returncode and error in p.stderr, (p.stdout, p.stderr)
        else:
            assert p.returncode == 0, p.stderr
        return p.stdout

    def stream(channel):
        client = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
        client.settimeout(5)
        client.connect(str(runtime / channel))
        return client

    def wait_valid(zones):
        return tof_state(runtime, lambda s: s["valid"] and s["resolution"] == zones)

    wait_valid(64)
    assert json.loads(ctl("status", "--json"))["freq_hz"] == 15
    ctl("set", "resolution=64", "freq_hz=16", error="arguments")
    ctl("set", "resolution=16", "freq_hz=60", "rotate_deg=90")
    wait_valid(16)
    ctl("save")
    assert "rotate_deg=90" in config.read_text().splitlines()
    with stream("state.sock") as state, stream("state-fast.sock") as fast:
        snapshot = state_until(state, lambda s: s["valid"])
        assert snapshot["grid"] == 4 and len(snapshot["distance_mm"]) == 16
        packet = fast.recv(4096)
        assert len(packet) == 609 and packet[:7] == b"MTOF\x01\x00\x10"
        assert struct.unpack_from("<I", packet, 605)[0] == binascii.crc32(packet[:605])
        poller = select.poll()
        poller.register(state, select.POLLHUP)
        assert poller.poll(4000), "slow ToF subscriber stayed connected"
    ctl("sleep")
    tof_state(runtime, lambda s: s["state"] == "power_saved")
    ctl("wake")
    wait_valid(16)
    ctl("sleep")
    tof_state(runtime, lambda s: s["state"] == "power_saved")
    with stream("state.sock") as state:
        state_until(state, lambda s: s["valid"])
    assert tof_control(runtime, "mock-unplug")["ok"]
    disconnected = tof_state(runtime, lambda s: s["state"] == "sleeping")
    assert not disconnected["valid"] and "distance_mm" not in disconnected and disconnected["disconnects"] == 1
    assert tof_control(runtime, "mock-plug")["ok"]
    tof_state(runtime, lambda s: s["state"] == "initializing")
    assert tof_control(runtime, "set freq_hz=15")["error"] == "busy"
    assert wait_valid(16)["reconnects"] == 2
    ctl("set", "idle_sleep_ms=150")
    tof_state(runtime, lambda s: s["state"] == "power_saved")
    with stream("state-fast.sock") as fast:
        assert len(fast.recv(4096)) == 609
        assert tof_control(runtime, "set resolution=64 freq_hz=15 idle_sleep_ms=0")["ok"]
        wait_valid(64)
    ctl("save")
    print("ToF CLI, atomic save, binary/JSON IPC, slow client, power and hotplug passed", flush=True)


def check_tof_http():
    with local_http.open(BASE + "/api/events?module=tof", timeout=5) as events:
        event_until(events, lambda s: s.get("valid"))
        headers = {"Origin": BASE, "Content-Type": "application/json"}
        for body in (b'{"resolution":64,"freq_hz":16}', b'{"hflip":0}', b'{"unknown":1}'):
            deny_tof_request(body, headers)
        request = Request(BASE + "/api/tof/scan", b"{}", headers)
        with local_http.open(request, timeout=4) as reply:
            assert json.load(reply)["ok"]
        request = Request(BASE + "/api/tof/set", b'{"hflip":true,"freq_hz":12}', headers)
        with local_http.open(request, timeout=4) as reply:
            assert json.load(reply)["ok"]
        event_until(events, lambda s: s.get("valid") and s["hflip"] and s["freq_hz"] == 12)


def deny_tof_request(body, headers):
    request = Request(BASE + "/api/tof/set", body, headers)
    try:
        local_http.open(request, timeout=4).close()
    except HTTPError as error:
        assert error.code == 400 and not json.load(error)["ok"]
        return
    raise AssertionError("invalid ToF request was accepted")


def main():
    assert pwd.getpwuid(os.getuid()).pw_name == "microduck"
    os.umask(0o007)
    with tempfile.TemporaryDirectory() as dirname, ExitStack() as stack:
        tmp = Path(dirname)
        device = tmp / "mcu"
        peer = SerialPeer(device)
        try:
            cam = start(stack, "camd")
            imu = start(stack, "at32-imud", device)
            view = start(stack, "microduck-view")
            tof_config = tmp / "tof.conf"
            tof = start(stack, "tofd", "--mock", "--config", tof_config)
            wait_for_open("cam")
            wait_for_open("imu")
            wait_for_open("tof")
            check_tof(tof_config)
            check_tof_http()
            check_camera(tmp)
            check_imu(peer)
            check_http()
            check_flash(peer)
            with seqpacket("imu", "state") as state:
                peer.close()
                peer = None
                state_until(state, lambda s: not s["online"] and not s["valid"])
                deadline = time.monotonic() + 2.6
                while time.monotonic() < deadline:
                    offline = json.loads(state.recv(4096))
                    assert not offline["online"] and not offline["valid"], offline
                peer = SerialPeer(device)
                state_until(state, lambda s: s["online"])
                os.write(peer.master, pose(500))
                state_until(state, lambda s: s["valid"] and s["seq"] == 500)
            with local_http.open(BASE + "/api/events?module=cam", timeout=8) as cam_events, \
                 local_http.open(BASE + "/api/events?module=imu", timeout=8) as imu_events, \
                 local_http.open(BASE + "/api/events?module=tof", timeout=8) as tof_events:
                assert event_until(cam_events, lambda s: True)["online"]
                assert event_until(imu_events, lambda s: True)["online"]
                stop(cam)
                event_until(tof_events, lambda s: s.get("valid"))
                stop(imu)
                stop(tof)
                for stream in (cam_events, imu_events, tof_events):
                    event_until(stream, lambda s: not s["online"] and s.get("state") == "unavailable")
                cam = start(stack, "camd")
                imu = start(stack, "at32-imud", device)
                assert event_until(cam_events, lambda s: s["online"])["fps"] == 19
                event_until(imu_events, lambda s: s["online"])
                os.write(peer.master, pose(501))
                event_until(imu_events, lambda s: s.get("valid") and s["seq"] == 501)
                tof = start(stack, "tofd", "--mock", "--config", tof_config)
                event_until(tof_events, lambda s: s.get("valid") and s["resolution"] == 64)
                assert all(proc.poll() is None for proc in (view, cam, imu, tof))
            print("PTY reconnect, HTTP 200/403/400 and same-connection SSE restart recovery passed", flush=True)
        finally:
            if peer:
                peer.close()


if __name__ == "__main__":
    if len(sys.argv) == 3:
        with tempfile.TemporaryDirectory() as directory:
            runtime = Path(directory)
            config = runtime / "tof.conf"
            with subprocess.Popen(
                [sys.argv[1], "--mock", "--config", config],
                env={**os.environ, "RUNTIME_DIRECTORY": str(runtime)},
            ) as process:
                try:
                    for _ in range(200):
                        if (runtime / "control.sock").is_socket():
                            break
                        time.sleep(0.01)
                    check_tof(config, Path(sys.argv[2]), runtime)
                finally:
                    process.terminate()
    else:
        main()
