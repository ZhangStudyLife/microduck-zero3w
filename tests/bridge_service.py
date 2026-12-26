"""Connect the native client and the real service to a simulated serial port."""
import fcntl
import os
from pathlib import Path
import select
import struct
import subprocess
import sys
import tempfile
import time
import tty

from bridge_peer import BridgePeer, TCGETS2, frame


def exercise(daemon, client, path, master, slave):
    tty.setraw(slave)
    model = BridgePeer()
    package = path / "test.ota.zip"
    package.write_bytes(model.package)
    endpoint = path / "bridge.sock"
    with subprocess.Popen([daemon, os.ttyname(slave)], env={**os.environ, "RUNTIME_DIRECTORY": str(path)}) as svc:
        try:
            deadline = time.monotonic() + 10
            while not endpoint.is_socket():
                assert svc.poll() is None and time.monotonic() < deadline
                time.sleep(.01)
            with subprocess.Popen([client, endpoint, package]) as app:
                pending = bytearray()
                try:
                    deadline = time.monotonic() + 40
                    while app.poll() is None:
                        assert svc.poll() is None and time.monotonic() < deadline
                        if not select.select([master], [], [], .05)[0]:
                            continue
                        pending.extend(os.read(master, 4096))
                        while len(pending) >= 4 and len(pending) >= 10 + pending[3]:
                            size = 10 + pending[3]
                            request = bytes(pending[:size])
                            del pending[:size]
                            seq, = struct.unpack_from("<I", request, 4)
                            kind, body = request[2], request[8:-2]
                            assert request == frame(kind, seq, body)
                            baud, = struct.unpack_from("=I", fcntl.ioctl(slave, TCGETS2, bytes(44)), 36)
                            if kind == 0x38 and body[4] == 3 and model.gen == 4:
                                model.scenario = "wrong-running-crc"
                            reply = model.reply(kind, seq, body, baud)
                            if reply:
                                os.write(master, reply)
                    assert app.returncode == 0
                    assert not model.confirmed and model.gen == 5 and not model.power
                    assert model.last_command == 2 and model.retries >= 1
                finally:
                    if app.poll() is None:
                        app.kill()
        finally:
            svc.terminate()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        master, slave = os.openpty()
        try:
            exercise(sys.argv[1], sys.argv[2], Path(tmp), master, slave)
        finally:
            os.close(master)
            os.close(slave)
