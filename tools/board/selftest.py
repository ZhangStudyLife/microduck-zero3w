#!/usr/bin/python3
"""Read-only acceptance checks for a running MicroDuck Zero 3W."""
import argparse
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
from urllib.request import ProxyHandler, build_opener


def command(*args, timeout=5, env=None):
    return subprocess.check_output(args, text=True, stderr=subprocess.PIPE, timeout=timeout, env=env).strip()


def hardware_groups():
    groups = set(command("id", "-nG", "microduck").split())
    required = {"video", "render", "dialout", "input", "audio", "gpio", "spi", "spidev"}
    if missing := required - groups:
        raise ValueError("missing " + ", ".join(sorted(missing)))
    return " ".join(sorted(required))


def overlays():
    entries, default, entry = {}, None, None
    for line in Path("/boot/extlinux/extlinux.conf").read_text().splitlines():
        words = line.partition("#")[0].split()
        if len(words) < 2:
            continue
        key = words[0].lower()
        if key == "default":
            default = words[1]
        elif key == "label":
            entry = entries[words[1]] = {}
        elif entry is not None and key in ("fdtoverlays", "append"):
            entry[key] = words[1:]
    boot = entries.get(default or next(iter(entries), None), {})
    enabled = {Path(p).name for p in boot.get("fdtoverlays", [])}
    bsp = Path("/usr/share/microduck/bsp")
    names = (bsp / "overlays.enabled").read_text().split()
    for name in names:
        path = Path("/boot/dtbo") / (name + ".dtbo")
        if path.name not in enabled or not path.is_file():
            raise ValueError(f"{name} missing from disk or the default boot entry")
    console = (bsp / "cmdline.fragment").read_text().strip()
    if console not in boot.get("append", []):
        raise ValueError(f"missing {console} in the default boot entry")
    return f"{len(names)} DTBO files, {console}"


def imu():
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(3)
        client.connect("@IMU_STATE_SOCK@")
        state = json.loads(client.recv(8192))
    return f"online={state['online']} valid={state['valid']}" if state["online"] else ""


def tof():
    state = json.loads(command("tofctl", "status", "--json"))
    return f"{state['grid']}x{state['grid']} {state['state']}" if state["online"] else ""


def view():
    with build_opener(ProxyHandler({})).open("http://127.0.0.1:8080/", timeout=3) as response:
        return "HTTP 200" if response.status == 200 and response.read(1) else ""


def hci0():
    info = command("hciconfig", "hci0", "-a")
    if "UP" not in info.split():
        raise ValueError("hci0 down")
    for line in info.splitlines():
        if "Link policy:" in line:
            policy = line.split("Link policy:", 1)[1].strip()
            if "SNIFF" in policy.split():
                raise ValueError(f"SNIFF enabled ({policy})")
            return f"UP ({policy})"
    return "UP"


def gamepad():
    fields = dict(item.split("=", 1) for item in command("gamepadctl", "raw-status").split())
    if fields.get("online") == "1":
        return fields.get("event", "online")
    state = fields.get("state", "offline")
    hint = " (run: sudo gamepadctl pair)" if state == "needs_pairing" else ""
    raise ValueError(f"state={state} paired={fields.get('paired', '?')} connected={fields.get('connected', '?')}{hint}")


def apt_source():
    # Read APT_CONFIG before system-wide update hooks and keep every write in tmp.
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        root.chmod(0o755)
        (root / "empty").mkdir()
        (root / "lists/partial").mkdir(parents=True)
        config = root / "apt.conf"
        config.write_text(f'''Dir::Etc::parts "{tmp}/empty"; Dir::Etc::main "/dev/null";
Dir::Etc::sourcelist "/etc/apt/sources.list.d/microduck.list"; Dir::Etc::sourceparts "{tmp}/empty";
Dir::State::lists "{tmp}/lists"; Dir::State::status "/dev/null";
Dir::Cache "{tmp}"; Dir::Log "{tmp}"; Acquire::Retries "2";
''')
        env = dict(os.environ, APT_CONFIG=str(config))
        command("apt-get", "update", "--error-on=any", env=env, timeout=90)
        signed = next((root / "lists").glob("*_InRelease"), None)
        if signed is None:
            raise ValueError("missing signed InRelease")
        command("gpgv", "--keyring", "/etc/apt/keyrings/microduck.gpg", signed)
        return bool(command("apt-cache", "show", "--no-all-versions", "microduck-zero3w-full", env=env))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--offline", action="store_true", help="skip the signed APT source check")
    args = parser.parse_args()
    failed = False

    def check(name, probe, optional=False):
        nonlocal failed
        try:
            detail = probe()
            passed = bool(detail)
        except (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError) as error:
            detail = (getattr(error, "stderr", "") or str(error)).strip()
            passed = False
        status = "OK" if passed else "SKIP" if optional else "FAIL"
        print(status, name, detail if isinstance(detail, str) else "", file=sys.stderr if status == "FAIL" else sys.stdout)
        failed |= status == "FAIL"
        return detail if passed else None

    units = [f"microduck-{name}.service" for name in ("cam", "imu", "gamepad", "voice", "view", "tof")]
    for unit in [*units, "aic8800-bt-nosniff.service"]:
        check(unit, lambda u=unit: command("systemctl", "is-active", u) == "active")
    control = "microduck-control.service"
    mode = check(f"{control} installed", lambda: command("systemctl", "show", "-p", "UnitFileState", "--value", control))
    if mode == "disabled":
        print(f"SKIP {control} (disabled by default)")
    elif mode:
        check(f"{control} enabled and active",
              lambda: mode in ("enabled", "enabled-runtime") and command("systemctl", "is-active", control) == "active")
        path = Path("@CONTROL_CLI_SOCK@")
        check(str(path), path.is_socket)
    if Path("/lib/systemd/system/microduck-bridge-latency.socket").exists():
        check("@BRIDGE_ACTIVITY_FIFO@", Path("@BRIDGE_ACTIVITY_FIFO@").is_fifo)
    if Path("/lib/systemd/system/microduck-control.socket").exists():
        check("@CONTROL_START_SOCK@", Path("@CONTROL_START_SOCK@").is_socket)
    if Path("@CONTROL_CLI_SOCK@").is_socket():
        for endpoint in ("@CONTROL_STATE_SOCK@", "@CONTROL_CMD_SOCK@"):
            check(endpoint, Path(endpoint).is_socket)
    for path in ("@CAM_STATE_SOCK@", "@CAM_CONTROL_SOCK@", "@CAM_STREAM_SOCK@", "@CAM_WARM_SOCK@", "@IMU_STATE_SOCK@",
                 "@IMU_FAST_SOCK@", "@IMU_CONTROL_SOCK@", "@BRIDGE_SOCK@", "@GAMEPAD_STATE_SOCK@", "@GAMEPAD_FAST_SOCK@",
                 "@GAMEPAD_CONTROL_SOCK@", "@VOICE_SOCK@", "@TOF_STATE_SOCK@", "@TOF_FAST_SOCK@", "@TOF_CONTROL_SOCK@"):
        check(path, Path(path).is_socket)
    for name, probe in (("groups", hardware_groups), ("boot", overlays), ("Web", view)):
        check(name, probe)
    check("cam", lambda: json.loads(command("camctl", "status", "--json"))["state"])
    check("voice", lambda: "{engine} {state}".format_map(json.loads(command("fridayctl", "status"))))
    check("hci0 UP", hci0)
    if args.offline:
        print("SKIP signed APT source (--offline)")
    else:
        check("signed APT source", apt_source)
    check("rkaiq_3A.service", lambda: command("systemctl", "is-active", "rkaiq_3A.service") == "active", True)
    check("IMX219 sensor", lambda: any(Path("/sys/bus/i2c/drivers/imx219").glob("[0-9]*-*")), True)
    check("IMU online", imu, True)
    check("ToF online", tof, True)
    check("gamepad online", gamepad, True)
    check("/etc/microduck/secrets.env", Path("/etc/microduck/secrets.env").is_file, True)
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
