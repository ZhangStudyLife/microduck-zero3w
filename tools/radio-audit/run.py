"""Measure graceful Zero 3W reboots from a Windows host with an independent console."""

import argparse
import ctypes
import datetime as dt
import json
from pathlib import Path
import re
import socket
import statistics
import subprocess
import sys
import threading
import time

import serial


def timestamp():
    return dt.datetime.now(dt.timezone(dt.timedelta(hours=8))).isoformat(timespec="seconds")


def console_log(port, path, stop, opened):
    try:
        with serial.Serial(port=None, baudrate=115200, timeout=0.3) as uart:
            uart.port = port
            uart.dtr = uart.rts = False
            uart.open()
            opened.set()
            with path.open("a", encoding="utf-8", buffering=1) as output, path.with_suffix(".bin").open("ab", buffering=0) as raw:
                while not stop.is_set():
                    chunk = uart.read_until(b"\n", size=4096)
                    if chunk:
                        raw.write(chunk)
                        line = chunk.decode("utf-8", "replace").rstrip("\r\n")
                        output.write(f"{timestamp()} {line}\n")
    except serial.SerialException as exc:
        with path.open("a", encoding="utf-8") as output:
            output.write(f"{timestamp()} [serial] {exc}\n")


def port_ready(host):
    try:
        with socket.create_connection((host, 22), 1.2) as sock:
            sock.settimeout(1.2)
            return sock.recv(128).startswith(b"SSH-")
    except OSError:
        return False


def fields(output):
    return dict(re.findall(r"(?m)^([a-z][a-z0-9_]*)=([^\r\n]+)", output))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", required=True)
    parser.add_argument("--ssh-helper", type=Path, required=True)
    parser.add_argument("--serial-helper", type=Path, required=True)
    parser.add_argument("--port", default="COM15")
    parser.add_argument("--count", type=int, default=50)
    parser.add_argument("--interval", type=int, default=340)
    parser.add_argument("--boot-timeout", type=int, default=150)
    parser.add_argument("--soak", type=int, default=1800)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    probe = Path(__file__).with_name("probe.sh").read_bytes().replace(b"\r\n", b"\n")
    identity = b'printf "hostname="\nhostname\nprintf "boot_id="\ncat /proc/sys/kernel/random/boot_id\n'
    reboot = b"systemd-run --quiet --on-active=4s --timer-property=AccuracySec=100ms --unit=zero3w-radio-audit-reboot /usr/bin/systemctl reboot\n"
    args.output.mkdir(parents=True, exist_ok=False)
    jsonl = args.output / "events.jsonl"

    def record(event, **values):
        row = {"time": timestamp(), "event": event, **values}
        with jsonl.open("a", encoding="utf-8") as f:
            f.write(json.dumps(row, ensure_ascii=False) + "\n")
        print(json.dumps(row, ensure_ascii=False), flush=True)

    def command(source, script, timeout):
        argv = [sys.executable, "-X", "utf8"]
        if source == "ssh":
            argv += [str(args.ssh_helper), "sudo"]
        else:
            argv += [str(args.serial_helper)]
        try:
            proc = subprocess.run(argv, input=script, capture_output=True, timeout=timeout)
            return proc.returncode, proc.stdout.decode("utf-8", "replace"), proc.stderr.decode("utf-8", "replace")
        except subprocess.TimeoutExpired:
            return 124, "", f"{source} command timed out"

    def probe_board(source, label):
        status, out, err = command(source, probe, 45 if source == "serial" else 20)
        (args.output / f"{label}-{source}.log").write_text(
            f"{timestamp()} exit={status}\n{out}\n{err}", encoding="utf-8"
        )
        data = fields(out)
        if status == 0 and data.get("hostname") == "radxa-zero3" and data.get("boot_id"):
            return data
        return {}

    def listen(label):
        halt = threading.Event()
        opened = threading.Event()
        reader = threading.Thread(target=console_log, args=(
            args.port, args.output / f"{label}-console.log", halt, opened
        ), daemon=True)
        reader.start()
        opened.wait(2)
        return halt, reader, opened.is_set()

    def monitor(until, round_number, phase):
        previous = None
        up = down = 0
        while time.monotonic() < until:
            available = port_ready(args.host)
            up += available
            down += not available
            if available != previous:
                record("ssh_probe_change", round=round_number, phase=phase, available=available)
                previous = available
            time.sleep(max(0, min(20, until - time.monotonic())))
        return up, down

    ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)
    results = []
    up_samples = down_samples = 0
    try:
        baseline = probe_board("ssh", "000-baseline")
        serial_baseline = probe_board("serial", "000-baseline")
        if not baseline or baseline.get("boot_id") != serial_baseline.get("boot_id"):
            raise RuntimeError("Could not verify that COM15 and SSH reach the same board")
        boot_id = baseline["boot_id"]
        source = "ssh"
        record("start", mode="warm_reboot", count=args.count, interval_s=args.interval,
               soak_s=args.soak, baseline=baseline, independent_serial=True)

        for number in range(1, args.count + 1):
            label = f"{number:03d}"
            identity_exit, identity_output, _ = command(source, identity, 22)
            current = fields(identity_output)
            if (identity_exit or current.get("hostname") != "radxa-zero3"
                    or current.get("boot_id") != boot_id):
                raise RuntimeError(f"Cannot verify the expected board and boot before round {number}")
            halt, reader, serial_open = listen(label) if source == "ssh" else (None, None, False)
            start = time.monotonic()
            try:
                status, out, err = command(source, reboot, 22)
                if halt is None:
                    halt, reader, serial_open = listen(label)
                record("reboot_requested", round=number, source=source, exit=status,
                       console_open=serial_open, previous_boot=boot_id)
                if status:
                    (args.output / f"{label}-reboot.log").write_text(out + err, encoding="utf-8")
                deadline = start + args.boot_timeout
                observed_down = False
                data = {}
                while time.monotonic() < deadline:
                    if not port_ready(args.host):
                        observed_down = True
                    else:
                        exit_code, output, _ = command("ssh", identity, 12)
                        found = fields(output)
                        if (exit_code == 0 and found.get("hostname") == "radxa-zero3"
                                and found.get("boot_id") and found["boot_id"] != boot_id):
                            data = probe_board("ssh", label)
                            if data.get("boot_id") == found["boot_id"]:
                                break
                            data = {}
                    time.sleep(1.5)
            finally:
                if halt is not None:
                    halt.set()
                    reader.join(3)
            delay = round(time.monotonic() - start, 2) if data else None
            source = "ssh" if data else "serial"
            if not data:
                data = probe_board("serial", label)
            distinct = bool(data.get("boot_id") and data["boot_id"] != boot_id)
            ssh_ok = bool(distinct and source == "ssh")
            row = {
                "round": number, "new_boot": distinct, "boot_id": data.get("boot_id"),
                "ssh_ok": ssh_ok, "observed_tcp_outage": observed_down,
                "ssh_verified_s": delay, "source": source,
                "wlan_present": data.get("wlan_present"), "ssid": data.get("ssid"),
                "ipv4": data.get("ipv4"), "gateway": data.get("gateway"),
                "hci_reply": data.get("hci_reply"), "reset_result": data.get("reset_result"),
                "pad_bonded": data.get("pad_bonded"), "pad_connected": data.get("pad_connected"),
                "gamepad": data.get("gamepad"), "kernel": data.get("kernel"),
            }
            results.append(row)
            record("boot_result", **row)
            if not distinct:
                raise RuntimeError(f"Round {number} did not produce a confirmed new boot ID")
            boot_id = data["boot_id"]
            if number < args.count:
                good, bad = monitor(start + args.interval, number, "between_reboots")
                up_samples += good
                down_samples += bad

        good, bad = monitor(time.monotonic() + args.soak, args.count, "final_soak")
        up_samples += good
        down_samples += bad
        record("final_probe", data=probe_board("ssh", "final"))
    except Exception as exc:
        record("aborted", error=str(exc))
        raise
    finally:
        delays = [r["ssh_verified_s"] for r in results if r["ssh_ok"]]
        summary = {
            "mode": "warm_reboot", "planned": args.count, "attempts": len(results),
            "distinct_boots": len({r["boot_id"] for r in results if r["new_boot"]}),
            "wifi_and_ssh": sum(bool(r["ssh_ok"] and r["ssid"] and r["ipv4"]) for r in results),
            "hci_replies": sum(r["hci_reply"] == "yes" for r in results),
            "gamepad_online": sum(r["pad_connected"] == "yes" and r["gamepad"] == "state=online online=1" for r in results),
            "ssh_verified_median_s": statistics.median(delays) if delays else None,
            "ssh_verified_max_s": max(delays, default=None),
            "out_of_reboot_ssh_samples_up": up_samples,
            "out_of_reboot_ssh_samples_down": down_samples,
        }
        (args.output / "summary.json").write_text(json.dumps(summary, indent=2), encoding="utf-8")
        record("summary", **summary)
        ctypes.windll.kernel32.SetThreadExecutionState(0x80000000)


if __name__ == "__main__":
    main()
