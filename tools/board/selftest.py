#!/usr/bin/python3
"""Read-only acceptance checks for a running MicroDuck Zero 3W."""
import json
from pathlib import Path
import socket
import subprocess
import sys
from urllib.request import ProxyHandler, build_opener


def command(*args):
    return subprocess.check_output(args, text=True, timeout=5).strip()


def services():
    units = [f"microduck-{name}.service" for name in ("cam", "imu", "gamepad", "voice", "view")]
    for unit in units:
        command("systemctl", "is-active", "--quiet", unit)
    return " ".join(units)


def sockets():
    paths = ("@CAM_STATE_SOCK@", "@CAM_CONTROL_SOCK@", "@CAM_STREAM_SOCK@", "@IMU_STATE_SOCK@",
             "@IMU_FAST_SOCK@", "@IMU_CONTROL_SOCK@", "@GAMEPAD_STATE_SOCK@", "@GAMEPAD_FAST_SOCK@",
             "@GAMEPAD_CONTROL_SOCK@", "@VOICE_SOCK@")
    missing = [path for path in paths if not Path(path).is_socket()]
    if missing:
        raise ValueError("missing " + ", ".join(missing))
    return f"{len(paths)} Unix sockets"


def hardware_groups():
    groups = set(command("id", "-nG", "microduck").split())
    required = {"video", "render", "dialout", "input", "audio", "gpio", "spi", "spidev"}
    if missing := required - groups:
        raise ValueError("missing " + ", ".join(sorted(missing)))
    return " ".join(sorted(required))


def overlays():
    names = Path("/usr/share/microduck/bsp/overlays.enabled").read_text().split()
    for name in names:
        path = Path("/boot/dtbo") / (name + ".dtbo")
        if not path.is_file():
            raise ValueError(f"{name} disabled or missing")
    return f"{len(names)} enabled DTBO files"


def imu():
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(3)
        client.connect("@IMU_STATE_SOCK@")
        state = json.loads(client.recv(8192))
    return f"online={state['online']} valid={state['valid']}"


def view():
    with build_opener(ProxyHandler({})).open("http://127.0.0.1:8080/", timeout=3) as response:
        if response.status != 200 or not response.read(1):
            raise ValueError(f"HTTP {response.status} or empty body")
        return "HTTP 200"


def gamepad():
    state = dict(item.split("=", 1) for item in command("gamepadctl", "raw-status").split() if "=" in item)
    return f"online={state['online']} state={state['state']}"


def voice():
    state = json.loads(command("fridayctl", "status"))
    return f"{state['engine']} {state['state']}"


def main():
    checks = (("services", services), ("sockets", sockets), ("groups", hardware_groups), ("overlays", overlays),
              ("cam", lambda: json.loads(command("camctl", "status", "--json"))["state"]),
              ("imu", imu), ("gamepad", gamepad), ("voice", voice), ("view", view))
    failed = False
    for name, check in checks:
        try:
            print(f"OK   {name}: {check()}")
        except (OSError, subprocess.SubprocessError, ValueError, KeyError) as error:
            print(f"FAIL {name}: {error}", file=sys.stderr)
            failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
