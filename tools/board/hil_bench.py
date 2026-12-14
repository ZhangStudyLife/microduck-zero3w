#!/usr/bin/env python3
"""Measure an installed MicroDuck board through read-only interfaces."""

import argparse
import array
import binascii
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from decimal import Decimal
import getpass
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shlex
import socket
import statistics
import struct
import subprocess
import sys
from threading import Event
import time

CAM_STATE_SOCK = "/run/microduck/cam/state.sock"
CAM_STREAM_SOCK = "/run/microduck/cam/stream.sock"
IMU_STATE_SOCK = "/run/microduck/imu/state.sock"
IMU_FAST_SOCK = "/run/microduck/imu/state-1khz.sock"
TOF_STATE_SOCK = "/run/microduck/tof/state.sock"
TOF_FAST_SOCK = "/run/microduck/tof/state-fast.sock"
TOF_FRAME = struct.Struct("<IHBBQIIhhB")
TOF_PACKET_SIZE = TOF_FRAME.size + 64 * (2 + 1 + 2 + 4) + 4
VOICE_CONFIG = Path("/etc/microduck/voice.conf")
FRIDAYD = "/usr/libexec/microduck/fridayd"
SERVICES = tuple(f"microduck-{name}" for name in ("cam", "imu", "gamepad", "voice", "view", "control", "tof"))
CAM_INIT = struct.Struct("<4I")
CAM_FRAME = struct.Struct("<QQIIIIHHI")
CAM_PROTOCOL = (0x4D43414D, 2, 8, 524288)
CAM_FLAGS = {"keyframe": 1, "mjpeg": 2, "h265": 4}
IMU_MAX_PACKET = 8 + 265
VOICE_TIMEOUT = 600
OPTIONAL = ("imu", "cam", "tof", "voice_bench")
IDLE_MIN_SECONDS = 600
IDLE_TAIL_SAMPLES = 120
IDLE_TEMP_MAX_C = 60.0

DEFAULT_THRESHOLDS = {
    "soc_temp_max_c": 78.0,
    "mem_available_min_mb": 180.0,
    "service_rss_max_mb": {
        "microduck-voice": 95.0, "microduck-view": 64.0, "microduck-cam": 96.0,
        "microduck-imu": 32.0, "microduck-gamepad": 32.0, "microduck-tof": 24.0,
    },
    "voice_cpu_mean_pct_max": 35.0,
    "imu_seq_gaps_max": 0,
    "imu_rate_relative_tolerance": 0.08,
    "imu_dt_p99_floor_ms": 5.0,
    "imu_dt_p99_rate_factor": 3000.0,
    "cam_first_frame_ms_max": 3000.0,
    "cam_configured_fps_ratio_min": 0.85,
    "cam_seq_gaps_max": 0,
    "tof_cpu_mean_pct_max": 3.0,
    "tof_configured_fps_ratio_min": 0.90,
    "tof_seq_gaps_max": 0,
    "voice_neg_false_alarms_max": 0,
    "voice_pos_recall_min": 0.90,
    "voice_rtf_max": 0.28,
    "voice_peak_mb_max": 75.0,
}


def finite_number(value):
    return type(value) in (int, float) and math.isfinite(value)


def kib_fields(text, *names):
    fields = {}
    for line in text.splitlines():
        key, _, raw = line.partition(":")
        if key in names:
            match = re.fullmatch(r"\s*(\d+)\s+kB\s*", raw)
            if not match:
                raise ValueError(f"invalid {key} in procfs")
            fields[key] = int(match[1])
    if missing := set(names) - fields.keys():
        raise ValueError(f"missing procfs fields: {', '.join(sorted(missing))}")
    return fields


def parse_meminfo(text):
    fields = kib_fields(text, "MemTotal", "MemAvailable")
    return {"mem_total_mb": fields["MemTotal"] / 1024, "mem_available_mb": fields["MemAvailable"] / 1024}


def parse_process_status(text):
    fields = kib_fields(text, "VmRSS", "VmHWM")
    return {"rss_mb": fields["VmRSS"] / 1024, "hwm_mb": fields["VmHWM"] / 1024}


def parse_process_stat(text):
    _, separator, tail = text.rpartition(")")
    fields = tail.split()
    if not separator or len(fields) <= 19:
        raise ValueError("incomplete /proc/<pid>/stat")
    # fields[0] starts at field 3 (state), after the entire parenthesized comm.
    return int(fields[11]), int(fields[12]), int(fields[19])


def read_temperatures(root=Path("/sys/class/thermal")):
    readings = {}
    for zone in sorted(root.glob("thermal_zone*")):
        if not (zone / "temp").is_file():
            continue
        try:
            label = (zone / "type").read_text().strip()
            temp_c = int((zone / "temp").read_text()) / 1000
        except (OSError, ValueError):
            continue
        readings[zone.name] = {"type": label or zone.name, "temp_c": temp_c}
    if not readings:
        raise ValueError("no readable thermal zones")
    return readings


def soc_temperature(temperatures):
    return max((reading["temp_c"] for reading in temperatures.values() if "soc" in reading["type"].casefold()),
               default=None)


def read_cpu_policy(policy):
    reading = {}
    for attribute, key, convert in (("scaling_cur_freq", "current_khz", int),
                                    ("scaling_governor", "governor", str)):
        try:
            reading[key] = convert((policy / attribute).read_text().strip())
        except (OSError, ValueError):
            reading[key] = None
    return reading


def time_in_state(policy):
    try:
        lines = (policy / "stats/time_in_state").read_text().splitlines()
        return {int(freq): int(ticks) for freq, ticks in (line.split() for line in lines)}
    except (OSError, ValueError):
        return {}


def residency_percent(before, after):
    if before.keys() != after.keys():
        return {}
    elapsed = {freq: after[freq] - count for freq, count in before.items()}
    total = sum(elapsed.values())
    if not total or any(count < 0 for count in elapsed.values()):
        return {}
    return {str(freq): round(count * 100 / total, 3) for freq, count in elapsed.items()}


def command(argv, timeout=5):
    return subprocess.run(argv, stdin=subprocess.DEVNULL, capture_output=True,
                          encoding="utf-8", errors="replace", timeout=timeout)


def collect_meta():
    try:
        result = command(["dpkg-query", "-W", "-f=${Version}", "microduck-zero3w-full"])
        version = result.stdout.strip() if result.returncode == 0 else "unknown"
    except (OSError, subprocess.SubprocessError):
        version = "unknown"
    return {
        "hostname": socket.gethostname(), "kernel": os.uname().release,
        "package_version": version or "unknown", "collected_at": datetime.now().astimezone().isoformat(),
        **parse_meminfo(Path("/proc/meminfo").read_text()),
    }


def parse_selftest(result):
    counts = Counter()
    for line in (result.stdout + "\n" + result.stderr).splitlines():
        if fields := line.split(maxsplit=1):
            counts[fields[0]] += 1
    status = "PASS" if result.returncode == 0 and counts["OK"] and not counts["FAIL"] else "FAIL"
    return {
        "status": status, "exit_code": result.returncode,
        "counts": {name: counts[name] for name in ("OK", "SKIP", "FAIL")},
        "stdout": result.stdout, "stderr": result.stderr,
    }


def collect_selftest():
    argv = ["microduck-selftest", "--offline"]
    sudo = ["sudo", "-n", "-u", "microduck"]
    if getpass.getuser() != "microduck":
        try:
            available = command([*sudo, "true"]).returncode == 0
        except FileNotFoundError:
            available = False
        if available:
            argv = sudo + argv
    return parse_selftest(command(argv, timeout=60))


def parse_unit_state(text):
    # systemctl --value does not guarantee the order specified by -p.
    values = text.split()
    state = next((value for value in values if not value.isdecimal()), None)
    pid = next((int(value) for value in values if value.isdecimal()), 0)
    if state is None or (state == "active" and not pid):
        raise ValueError("missing ActiveState or active MainPID")
    return {"state": state, "pid": pid}


def collect_resources(seconds):
    services = {}
    readings = {}
    errors = []
    for name in SERVICES:
        try:
            result = command(["systemctl", "show", "-p", "ActiveState", "-p", "MainPID", "--value", f"{name}.service"])
            result.check_returncode()
            services[name] = parse_unit_state(result.stdout)
            if services[name]["state"] == "active":
                readings[name] = []
        except (OSError, ValueError, subprocess.SubprocessError) as error:
            services[name] = {"state": "unknown", "error": str(error)}
            errors.append(f"{name}: {error}")

    available = []
    zones = {}
    soc = []
    policies = {policy: [] for policy in sorted(Path("/sys/devices/system/cpu/cpufreq").glob("policy*"))}
    initial_ticks = {policy: time_in_state(policy) for policy in policies}
    hz = os.sysconf("SC_CLK_TCK")
    start = time.monotonic()
    for tick in range(seconds + 1):
        time.sleep(max(0, start + tick - time.monotonic()))
        available.append(parse_meminfo(Path("/proc/meminfo").read_text())["mem_available_mb"])
        temperatures = read_temperatures()
        soc.append(soc_temperature(temperatures))
        for zone, value in temperatures.items():
            zones.setdefault(zone, {"type": value["type"], "samples_c": []})["samples_c"].append(value["temp_c"])
        for policy, samples in policies.items():
            samples.append(read_cpu_policy(policy))
        for name, samples in readings.items():
            service = services[name]
            if "error" in service:
                continue
            proc = Path("/proc") / str(service["pid"])
            try:
                before = parse_process_stat((proc / "stat").read_text(errors="replace"))
                memory = parse_process_status((proc / "status").read_text(errors="replace"))
                user, system, started = parse_process_stat((proc / "stat").read_text(errors="replace"))
                if started != before[2] or (samples and (started != samples[0][2] or user + system < samples[-1][1])):
                    raise ValueError("process changed during sampling")
                samples.append((time.monotonic(), user + system, started, memory))
            except (OSError, ValueError) as error:
                service["error"] = str(error)
                errors.append(f"{name}: {error}")

    for name, samples in readings.items():
        if len(samples) > 1:
            first, last = samples[0], samples[-1]
            services[name].update({
                "samples": len(samples),
                "cpu_mean_pct": 100 * (last[1] - first[1]) / (hz * (last[0] - first[0])),
                "rss_peak_mb": max(sample[3]["rss_mb"] for sample in samples),
                "hwm_peak_mb": max(sample[3]["hwm_mb"] for sample in samples),
            })
    if None in soc:
        errors.append("no readable SoC thermal zone for one or more samples")
    measured = [temperature for temperature in soc if temperature is not None]
    return {
        "status": "FAIL" if errors else "PASS", "errors": errors, "duration_s": time.monotonic() - start,
        "samples": len(soc), "services": services, "thermal_zones": zones,
        "soc_temp_mean_c": statistics.fmean(measured) if measured else None,
        "soc_temp_max_c": max(measured, default=None), "soc_samples_c": soc,
        "cpu_policies": {policy.name: samples for policy, samples in policies.items()},
        "cpu_residency_pct": {p.name: residency_percent(initial_ticks[p], time_in_state(p)) for p in policies},
        "mem_available_min_mb": min(available),
    }


def collect_active_limits(done):
    temperatures, available = [], []
    while True:
        temperature = soc_temperature(read_temperatures())
        if temperature is None:
            raise ValueError("no readable SoC thermal zone")
        temperatures.append(temperature)
        available.append(parse_meminfo(Path("/proc/meminfo").read_text())["mem_available_mb"])
        if done.is_set():
            break
        done.wait(1)
    return {"status": "PASS", "samples": len(temperatures), "soc_temp_max_c": max(temperatures),
            "mem_available_min_mb": min(available)}


def parse_imu_frame(packet):
    if not 18 <= len(packet) <= IMU_MAX_PACKET or packet[8:11] != b"\xa5\x5a\x01" or len(packet) != 18 + packet[11]:
        raise ValueError("invalid AT32 attitude frame")
    stamp, = struct.unpack_from("<Q", packet)
    seq, = struct.unpack_from("<I", packet, 12)
    return seq, stamp


def percentile(ordered, fraction):
    lower = (len(ordered) - 1) * fraction
    index = int(lower)
    upper = min(index + 1, len(ordered) - 1)
    return ordered[index] + (ordered[upper] - ordered[index]) * (lower - index)


def stream_statistics(samples, seq_bits):
    if len(samples) < 2:
        raise ValueError(f"need at least two stream frames (received {len(samples)})")
    intervals = []
    gaps = 0
    mask = (1 << seq_bits) - 1
    for (prev_seq, prev_stamp), (seq, stamp) in zip(samples, samples[1:], strict=False):
        if stamp <= prev_stamp:
            raise ValueError("stream timestamps did not increase")
        gaps += seq != ((prev_seq + 1) & mask)
        intervals.append((stamp - prev_stamp) / 1e6)
    intervals.sort()
    duration = (samples[-1][1] - samples[0][1]) / 1e9
    return {
        "frames": len(samples), "duration_s": duration, "rate_hz": (len(samples) - 1) / duration,
        "seq_gaps": gaps, "dt_p50_ms": percentile(intervals, 0.50), "dt_p95_ms": percentile(intervals, 0.95),
        "dt_p99_ms": percentile(intervals, 0.99), "dt_max_ms": intervals[-1],
    }


def imu_statistics(packets):
    return stream_statistics([parse_imu_frame(packet) for packet in packets], 32)


def imu_state_statistics(packets, connected_ns):
    arrivals = []
    for packet, arrived in packets:
        state = json.loads(packet)
        if state.get("online") is not True:
            raise ValueError("IMU went offline during state sampling")
        if state.get("valid") is True:
            arrivals.append((len(arrivals), arrived))
    metrics = stream_statistics(arrivals, 32)
    # The regular socket samples the latest pose. MCU sequence jumps are expected here.
    del metrics["seq_gaps"]
    return {**metrics, "first_valid_ms": (arrivals[0][1] - connected_ns) / 1e6}


def read_state(path, timeout=2):
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(timeout)
        client.connect(path)
        packet = client.recv(8193)
    if not packet:
        raise ConnectionError("state socket closed")
    if len(packet) > 8192:
        raise ValueError("oversized state packet")
    state = json.loads(packet)
    if not isinstance(state, dict):
        raise ValueError("state packet is not a JSON object")
    return state


def receive_stream(client, size, seconds):
    deadline = time.monotonic() + seconds
    while (remaining := deadline - time.monotonic()) > 0:
        client.settimeout(remaining)
        try:
            packet = client.recv(size + 1)
        except TimeoutError:
            break
        if not packet:
            raise ConnectionError("stream socket closed")
        if len(packet) > size:
            raise ValueError("oversized stream packet")
        yield packet


def collect_imu(seconds):
    try:
        state = read_state(IMU_STATE_SOCK)
    except (FileNotFoundError, ConnectionError, TimeoutError):
        return {"status": "SKIP", "reason": "hardware offline"}
    if state["online"] is False:
        return {"status": "SKIP", "reason": "hardware offline"}
    rate = state["status"]["rate"]
    if state["online"] is not True or not finite_number(rate) or rate <= 0:
        raise ValueError("missing online IMU configuration rate")
    # Let the last subscription leave and the daemon reach its idle polling period.
    time.sleep(0.2)
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(2)
        connected = time.monotonic_ns()
        client.connect(IMU_FAST_SOCK)
        packets = receive_stream(client, IMU_MAX_PACKET, seconds)
        first = next(packets, None)
        if first is None:
            raise ValueError("IMU fast subscriber received no frames")
        first_frame_ms = (time.monotonic_ns() - connected) / 1e6
        metrics = imu_statistics([first, *packets])
    time.sleep(0.2)
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(2)
        connected = time.monotonic_ns()
        client.connect(IMU_STATE_SOCK)
        regular = imu_state_statistics(((packet, time.monotonic_ns())
                                        for packet in receive_stream(client, 8192, seconds)), connected)
    return {"status": "PASS", "configured_rate_hz": rate, "first_frame_ms": first_frame_ms,
            "regular": regular, **metrics}


def parse_tof_frame(packet):
    if len(packet) != TOF_PACKET_SIZE:
        raise ValueError("invalid ToF fast packet length")
    if binascii.crc32(packet[:-4]) != struct.unpack_from("<I", packet, len(packet) - 4)[0]:
        raise ValueError("invalid ToF fast packet checksum")
    magic, version, zones, stream, stamp, seq, spi_us, _, _, valid = TOF_FRAME.unpack_from(packet)
    if (magic, version) != (0x464F544D, 1) or zones not in (16, 64) or stream == 255 or valid > zones:
        raise ValueError("invalid ToF fast packet fields")
    return seq, stamp, spi_us, valid, zones


def measure_tof(seconds):
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as state_client:
        state_client.settimeout(3)
        state_client.connect(TOF_STATE_SOCK)
        deadline = time.monotonic() + 5
        while True:
            state = json.loads(state_client.recv(3200))
            if state.get("state") == "sleeping" and state.get("error") == "-":
                return {"status": "SKIP", "reason": "ToF sensor detached"}
            if state.get("valid") is True and state.get("online") is True:
                break
            if time.monotonic() >= deadline:
                raise ValueError(f"ToF did not produce a valid frame: {state.get('state')} {state.get('error')}")
        configured = state["freq_hz"]
        if not finite_number(configured) or configured <= 0:
            raise ValueError("missing online ToF configuration frequency")
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(2)
        client.connect(TOF_FAST_SOCK)
        frames = [parse_tof_frame(packet) for packet in receive_stream(client, TOF_PACKET_SIZE, seconds)]
        final = read_state(TOF_STATE_SOCK)
    if (final.get("state") != "ranging" or
            any(state.get(key) != final.get(key) for key in ("freq_hz", "resolution", "reconnects", "disconnects")) or
            any(zones != state["resolution"] for _, _, _, _, zones in frames)):
        raise ValueError("ToF state or configuration changed while sampling")
    metrics = stream_statistics([(seq, stamp) for seq, stamp, _, _, _ in frames], 32)
    spi = sorted(spi_us for _, _, spi_us, _, _ in frames)
    return {
        "status": "PASS", "configured_fps": configured, "resolution": state["resolution"],
        "actual_fps": metrics["rate_hz"], **metrics,
        "spi_read_mean_us": statistics.fmean(spi), "spi_read_p99_us": percentile(spi, 0.99),
        "valid_zone_ratio": statistics.fmean(valid / zones for _, _, _, valid, zones in frames),
    }


def receive_cam_init(client):
    fds = array.array("i")
    data, rights, flags, _ = client.recvmsg(CAM_INIT.size, socket.CMSG_SPACE(fds.itemsize))
    try:
        for level, kind, value in rights:
            if level == socket.SOL_SOCKET and kind == socket.SCM_RIGHTS:
                fds.frombytes(value[:len(value) - len(value) % fds.itemsize])
        if not data:
            raise ConnectionError("camera stream closed during handshake")
        if flags & (socket.MSG_TRUNC | socket.MSG_CTRUNC) or len(fds) != 1 or len(data) != CAM_INIT.size:
            raise ValueError("incomplete camera stream handshake")
        if CAM_INIT.unpack(data) != CAM_PROTOCOL:
            raise ValueError("unsupported camera stream protocol")
    finally:
        for fd in fds:
            os.close(fd)


def parse_cam_frame(packet):
    if len(packet) != CAM_FRAME.size:
        raise ValueError("invalid CamFrameDesc size")
    seq, stamp, slot, offset, size, flags, width, height, _ = CAM_FRAME.unpack(packet)
    slots, stride = CAM_PROTOCOL[2:]
    if not seq or slot >= slots or offset != slot * stride or not 0 < size <= stride or not width or not height:
        raise ValueError("invalid CamFrameDesc fields")
    return seq, stamp, flags, width, height


def cam_statistics(packets, first_frame_ms):
    frames = [parse_cam_frame(packet) for packet in packets]
    stats = stream_statistics([(seq, stamp) for seq, stamp, _, _, _ in frames], 64)
    _, _, _, width, height = frames[-1]
    return {
        "first_frame_ms": first_frame_ms, "frames": stats["frames"], "duration_s": stats["duration_s"],
        "actual_fps": stats["rate_hz"], "seq_gaps": stats["seq_gaps"], "frame_dt_p99_ms": stats["dt_p99_ms"],
        "width": width, "height": height,
        "flags_summary": {label: sum(bool(frame[2] & bit) for frame in frames) for label, bit in CAM_FLAGS.items()},
    }


def camera_idle(viewers_before):
    deadline = time.monotonic() + 3.5
    viewers = None
    while (remaining := deadline - time.monotonic()) > 0:
        try:
            state = read_state(CAM_STATE_SOCK, min(remaining, 1))
        except (OSError, ValueError):
            break
        viewers = state.get("viewers")
        if viewers == 0 and state.get("state") == "idle":
            return {"returned_idle": True, "viewers_after": viewers}
        if viewers_before and isinstance(viewers, int) and 0 < viewers <= viewers_before:
            break
        time.sleep(max(0, min(0.25, deadline - time.monotonic())))
    return {"returned_idle": False, "viewers_after": viewers}


def collect_cam(seconds):
    try:
        state = read_state(CAM_STATE_SOCK)
    except (FileNotFoundError, ConnectionError, TimeoutError):
        return {"status": "SKIP", "reason": "hardware offline"}
    if state["state"] == "offline":
        return {"status": "SKIP", "reason": "hardware offline"}
    if state["online"] is not True:
        raise ValueError(f"camera state {state['state']}: {state.get('error', 'unavailable')}")
    fps = state["fps"]
    if not finite_number(fps) or fps <= 0:
        raise ValueError("missing configured camera fps")
    with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
        client.settimeout(5)
        start = time.monotonic()
        try:
            client.connect(CAM_STREAM_SOCK)
            receive_cam_init(client)
            client.settimeout(max(0.001, 5 - (time.monotonic() - start)))
            first = client.recv(CAM_FRAME.size + 1)
            if not first:
                raise ConnectionError("camera stream closed before the first frame")
        except (ConnectionError, TimeoutError):
            # An idle camera discovers a missing sensor when its first viewer connects.
            if read_state(CAM_STATE_SOCK)["state"] == "offline":
                return {"status": "SKIP", "reason": "hardware offline"}
            raise
        first_ms = (time.monotonic() - start) * 1000
        metrics = cam_statistics([first, *receive_stream(client, CAM_FRAME.size, seconds)], first_ms)
    return {
        "status": "PASS", "configured_fps": fps, "codec": state["codec"],
        "configured_width": state["width"], "configured_height": state["height"],
        "viewers_before": state["viewers"], **metrics, **camera_idle(state["viewers"]),
    }


VOICE_FILE = re.compile(
    r"FILE=(.+) DUR_MS=(\d+) HITS=(\d+) FIRST_MS=(-?\d+) PEAK=\S+ KW=.* INF_MS=\S+ RTF=\S+"
)


def parse_voice_bench(output):
    files = []
    summary = None
    for line in output.splitlines():
        if line.startswith("FILE="):
            match = VOICE_FILE.fullmatch(line)
            if not match:
                raise ValueError(f"invalid fridayd FILE line: {line}")
            path, duration, hits, first = match.groups()
            files.append({"path": path, "dur_ms": int(duration), "hits": int(hits), "first_ms": int(first)})
        elif line.startswith("SUMMARY "):
            if summary is not None:
                raise ValueError("duplicate fridayd SUMMARY")
            summary = dict(field.split("=", 1) for field in line.split()[1:])
    if summary is None:
        raise ValueError("missing fridayd SUMMARY")
    try:
        numbers = {key: int(summary[key]) for key in ("files", "hit_files", "total_hits")}
        numbers.update({key: float(summary[key]) for key in ("total_dur_s", "total_inf_s", "rtf", "peak_mb")})
    except (KeyError, ValueError) as error:
        raise ValueError(f"invalid fridayd SUMMARY: {error}") from error
    if (not files or len(files) != numbers["files"] or sum(item["hits"] > 0 for item in files) != numbers["hit_files"]
            or sum(item["hits"] for item in files) != numbers["total_hits"]
            or any(item["first_ms"] < 0 for item in files if item["hits"] > 0)
            or any(not finite_number(value) or value < 0 for value in numbers.values())):
        raise ValueError("inconsistent fridayd FILE and SUMMARY metrics")
    return {**numbers, "samples": files}


def voice_statistics(positive, negative):
    pos_dur, neg_dur = positive["total_dur_s"], negative["total_dur_s"]
    if pos_dur <= 0 or neg_dur <= 0:
        raise ValueError("both WAV groups must have a positive duration")
    first_ms = [sample["first_ms"] for sample in positive["samples"] if sample["hits"]]
    return {
        "pos_files": positive["files"], "pos_hits": positive["hit_files"],
        "pos_recall": positive["hit_files"] / positive["files"],
        "pos_mean_first_ms": statistics.fmean(first_ms) if first_ms else None,
        "neg_files": negative["files"], "neg_false_alarms": negative["total_hits"], "neg_dur_s": neg_dur,
        "fa_per_hour": negative["total_hits"] * 3600 / neg_dur,
        "rtf": (positive["total_inf_s"] + negative["total_inf_s"]) / (pos_dur + neg_dur),
        "peak_mb": max(positive["peak_mb"], negative["peak_mb"]),
        "positive": positive, "negative": negative,
    }


def voice_options(args):
    try:
        config = json.loads(VOICE_CONFIG.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        config = {}
    if not isinstance(config, dict):
        config = {}
    configured = config.get("kws_engine") or "sherpa-zhen-c16-int8"
    engine = args.voice_engine or configured
    if not isinstance(engine, str) or not re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9.-]*", engine):
        raise ValueError("invalid voice engine")
    default_threshold = 0.8 if engine == "tcn-friday" else 0.2 if engine == "sherpa-zhen-c16-int8" else 0.25
    values = {
        "agc": config.get("agc", True), "gain": config.get("gain", 16), "boost": config.get("boost", 1.5),
        "thresh": config.get("thresh", default_threshold) if engine == configured else default_threshold,
    }
    for key in values:
        override = getattr(args, f"voice_{key}")
        if override is not None:
            values[key] = override
    if values["agc"] not in (0, 1):
        raise ValueError("voice agc must be 0 or 1")
    values["agc"] = int(values["agc"])
    for key, (low, high) in {"gain": (1, 64), "thresh": (0.01, 0.999), "boost": (0.1, 5)}.items():
        if not finite_number(values[key]) or not low <= values[key] <= high:
            raise ValueError(f"voice {key} must be within {low}..{high}")
    return {"engine": engine, **values, "threads": 1}


def collect_voice(args):
    root = Path(args.voice_wavs).absolute()
    groups = [sorted(path for path in (root / group).glob("*.wav") if path.is_file()) for group in ("pos", "neg")]
    if not all(groups):
        return {"status": "SKIP", "reason": f"both WAV sets are required: {root}/pos/*.wav and {root}/neg/*.wav"}
    settings = voice_options(args)
    argv = [FRIDAYD, "bench", settings["engine"]]
    for option in ("agc", "gain", "thresh", "boost", "threads"):
        argv.extend((f"--{option}", str(settings[option])))
    if args.voice_vad is not None:
        argv.extend(("--config", str(VOICE_CONFIG), "--vad", str(args.voice_vad)))
    runs = []
    corpus = []
    elapsed = 0.0
    cpu = 0.0
    for group, paths in zip(("pos", "neg"), groups, strict=True):
        fingerprints = []
        for path in paths:
            with path.open("rb") as wav:
                fingerprints.append(hashlib.file_digest(wav, "sha256").hexdigest())
        corpus.append(sorted(fingerprints))
        began = time.monotonic()
        before = os.times()
        result = command([*argv, *map(str, paths)], timeout=VOICE_TIMEOUT)
        after = os.times()
        elapsed += time.monotonic() - began
        cpu += (after.children_user - before.children_user) + (after.children_system - before.children_system)
        if result.returncode:
            raise ValueError(f"fridayd bench {group} exited {result.returncode}: {result.stderr.strip()}")
        runs.append(parse_voice_bench(result.stdout))
    return {"status": "PASS", "settings": settings, "vad_enabled": args.voice_vad,
            "corpus_sha256": corpus, "cpu_mean_pct": 100 * cpu / elapsed if elapsed > 0 else None,
            **voice_statistics(*runs)}


def run_probe(probe, *args):
    try:
        return probe(*args)
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as error:
        return {"status": "FAIL", "reason": str(error)}


def collect_board(args):
    meta = run_probe(collect_meta)
    if args.resources_only:
        resources = run_probe(collect_resources, args.resource_seconds)
        return {"meta": meta, "resources": {**resources, "workload": "idle"}}
    selftest = run_probe(collect_selftest)
    # Keep the fast ToF stream open across the resource window to measure CPU under load.
    with ThreadPoolExecutor(max_workers=2) as workers:
        tof = workers.submit(run_probe, measure_tof, args.resource_seconds)
        resources = run_probe(collect_resources, args.resource_seconds)
        done = Event()
        active_limits = workers.submit(run_probe, collect_active_limits, done)
        try:
            tof_result = tof.result()
            imu = run_probe(collect_imu, args.imu_seconds)
            cam = run_probe(collect_cam, args.cam_seconds)
            voice = run_probe(collect_voice, args)
        finally:
            done.set()
    return {
        "meta": meta,
        "selftest": selftest,
        "resources": {**resources, "workload": "tof"},
        "active_limits": active_limits.result(),
        "tof": tof_result,
        "imu": imu,
        "cam": cam,
        "voice_bench": voice,
    }


def threshold_config(overrides=None):
    limits = dict(DEFAULT_THRESHOLDS)
    limits["service_rss_max_mb"] = DEFAULT_THRESHOLDS["service_rss_max_mb"].copy()
    if overrides is None:
        return limits
    if not isinstance(overrides, dict):
        raise ValueError("thresholds must be a JSON object")
    for key, value in overrides.items():
        if key not in limits:
            raise ValueError(f"unknown threshold: {key}")
        if key == "service_rss_max_mb":
            if not isinstance(value, dict) or any(
                unit not in SERVICES or not finite_number(limit) or limit < 0 for unit, limit in value.items()
            ):
                raise ValueError("service_rss_max_mb must map known services to nonnegative numbers")
            limits[key].update(value)
        elif finite_number(value) and value >= 0:
            limits[key] = value
        else:
            raise ValueError(f"{key} must be a finite nonnegative number")
    return limits


def compare_baseline(report, baseline):
    comparisons = []

    def add(metric, previous, current, regressed, rule, reason=None):
        if reason or not (finite_number(previous) and finite_number(current)):
            comparisons.append({"metric": metric, "baseline": previous, "current": current,
                                "delta": None, "status": "SKIP", "reason": reason or "measurement unavailable"})
            return
        failed = regressed(Decimal(str(previous)), Decimal(str(current)))
        comparisons.append({
            "metric": metric, "baseline": previous, "current": current, "delta": current - previous,
            "status": "FAIL" if failed else "PASS", "rule": rule,
        })

    def metric_value(record, section, key):
        group = record.get(section, {})
        if group.get("status") != "PASS":
            return None
        if section == "imu" and key.startswith("regular."):
            return group.get("regular", {}).get(key.removeprefix("regular."))
        return group.get(key)

    def service_rss(record, name):
        service = record.get("resources", {}).get("services", {}).get(name, {})
        return service.get("rss_peak_mb") if service.get("state") == "active" else None

    def workload(record):
        return record.get("resources", {}).get("workload", "tof")

    old_temperature = baseline.get("idle_temperature", {}).get("steady_c")
    new_temperature = report.get("idle_temperature", {}).get("steady_c")
    add("idle_temperature.steady_c", old_temperature, new_temperature, lambda _old, new: new >= IDLE_TEMP_MAX_C,
        "steady SoC temperature must be below 60 C")
    for service in SERVICES:
        add(f"resources.{service}.rss_peak_mb", service_rss(baseline, service), service_rss(report, service),
            lambda old, new: new > old * Decimal("1.20") and new - old > 5,
            "RSS increased by more than 20% and 5 MB",
            "resource workloads differ" if workload(report) != workload(baseline) else None)
    settings = {"imu": ("configured_rate_hz",), "cam": ("configured_fps", "configured_width", "configured_height", "codec"),
                "tof": ("configured_fps", "resolution"), "voice_bench": ("settings", "corpus_sha256")}
    for section, key, regressed, rule in (
        ("voice_bench", "rtf", lambda old, new: new * Decimal("0.90") > old, "voice throughput below 90% of baseline"),
        ("voice_bench", "pos_recall", lambda old, new: new < old, "recall dropped below baseline"),
        ("voice_bench", "neg_false_alarms", lambda old, new: old == 0 < new, "false alarms increased from zero"),
        ("imu", "dt_p99_ms", lambda old, new: new > old, "IMU fast p99 increased"),
        ("imu", "rate_hz", lambda old, new: new < old * Decimal("0.90"), "IMU throughput below 90% of baseline"),
        ("imu", "regular.dt_p99_ms", lambda old, new: new > old, "IMU regular p99 increased"),
        ("imu", "regular.rate_hz", lambda old, new: new < old * Decimal("0.90"),
         "IMU regular throughput below 90% of baseline"),
        ("cam", "actual_fps", lambda old, new: new < old * Decimal("0.90"), "camera FPS dropped by more than 10%"),
        ("tof", "actual_fps", lambda old, new: new < old * Decimal("0.90"), "ToF FPS dropped by more than 10%"),
    ):
        previous, current = baseline.get(section, {}), report.get(section, {})
        different = [field for field in settings[section] if field in previous and field in current
                     and previous[field] != current[field]]
        add(f"{section}.{key}", metric_value(baseline, section, key), metric_value(report, section, key),
            regressed, rule, f"different {', '.join(different)}" if different else None)
    return comparisons


def idle_temperature(resources):
    target = {"target_c": IDLE_TEMP_MAX_C}
    if resources.get("workload") != "idle":
        return {**target, "status": "SKIP", "reason": "requires --resources-only"}
    samples = resources.get("soc_samples_c", [])
    if (resources.get("status") != "PASS" or len(samples) <= IDLE_MIN_SECONDS
            or resources.get("duration_s", 0) < IDLE_MIN_SECONDS or not all(map(finite_number, samples))):
        return {**target, "status": "SKIP", "reason": "requires a valid 600 s idle window"}
    tail = samples[-IDLE_TAIL_SAMPLES:]
    steady = statistics.fmean(tail)
    half = IDLE_TAIL_SAMPLES // 2
    return {**target, "status": "PASS" if steady < IDLE_TEMP_MAX_C else "FAIL", "steady_c": steady,
            "tail_samples": len(tail), "tail_delta_c": statistics.fmean(tail[half:]) - statistics.fmean(tail[:half])}


def evaluate_report(report, thresholds=None, baseline=None, *, required=()):
    limits = threshold_config(thresholds)
    result = dict(report)
    failures = []

    def bound(metric, value, limit, *, minimum=False, exclusive=False):
        if not finite_number(value):
            failures.append(f"{metric}: missing or invalid measurement")
        elif minimum and value < limit:
            failures.append(f"{metric}: {value:g} < {limit:g}")
        elif not minimum and value > limit:
            failures.append(f"{metric}: {value:g} > {limit:g}")
        elif exclusive and value == limit:
            failures.append(f"{metric}: {value:g} must be < {limit:g}")

    resources = result.get("resources", {})
    idle_only = resources.get("workload") == "idle"
    probes = ("meta", "resources") if idle_only else ("meta", "selftest", "resources", *OPTIONAL)
    for name in (*probes, "active_limits", "view_e2e"):
        if name in ("view_e2e", "active_limits") and name not in result:
            continue
        group = result.get(name, {})
        status = group.get("status", "PASS" if name == "meta" and group else None)
        if status == "SKIP" and name in required:
            reason = f"required but unavailable ({group.get('reason', 'no reason')})"
            result[name] = {**group, "status": "FAIL", "reason": reason}
            failures.append(f"{name}: {reason}")
        elif status == "FAIL":
            reason = group.get("reason") or "; ".join(group.get("errors", []))
            if not reason and group.get("exit_code") is not None:
                reason = f"exit {group['exit_code']}"
            failures.append(f"{name}: {reason or 'probe failed'}")
        elif status != "PASS" and (name not in OPTIONAL or status != "SKIP"):
            failures.append(f"{name}: invalid or missing probe status")

    if result.get("selftest", {}).get("status") == "PASS":
        bound("selftest.exit_code", abs(result["selftest"].get("exit_code", 1)), 0)
    for section in ("resources", "active_limits"):
        if result.get(section, {}).get("status") != "PASS":
            continue
        window = result[section]
        bound(f"{section}.soc_temp_max_c", window.get("soc_temp_max_c"), limits["soc_temp_max_c"], exclusive=True)
        bound(f"{section}.mem_available_min_mb", window.get("mem_available_min_mb"),
              limits["mem_available_min_mb"], minimum=True)
    result["idle_temperature"] = idle_temperature(resources)
    if result["idle_temperature"]["status"] == "FAIL":
        temperature = result["idle_temperature"]["steady_c"]
        failures.append(f"idle_temperature.steady_c: {temperature:g} must be < {IDLE_TEMP_MAX_C:g}")
    if resources.get("status") == "PASS":
        services = resources.get("services", {})
        for name in SERVICES:
            if name not in services:
                failures.append(f"resources.{name}: missing service state")
                continue
            service = services[name]
            if service.get("state") != "active":
                continue
            if name in limits["service_rss_max_mb"]:
                bound(f"resources.{name}.rss_peak_mb", service.get("rss_peak_mb"), limits["service_rss_max_mb"][name])
            if name == "microduck-voice":
                bound(f"resources.{name}.cpu_mean_pct", service.get("cpu_mean_pct"), limits["voice_cpu_mean_pct_max"])
            if name == "microduck-tof":
                bound(f"resources.{name}.cpu_mean_pct", service.get("cpu_mean_pct"), limits["tof_cpu_mean_pct_max"])
    if (imu := result.get("imu", {})).get("status") == "PASS":
        bound("imu.seq_gaps", imu.get("seq_gaps"), limits["imu_seq_gaps_max"])
        configured = imu.get("configured_rate_hz")
        if finite_number(configured) and configured > 0:
            tolerance = limits["imu_rate_relative_tolerance"] * configured
            bound("imu.rate_hz", imu.get("rate_hz"), configured - tolerance, minimum=True)
            bound("imu.rate_hz", imu.get("rate_hz"), configured + tolerance)
            bound("imu.dt_p99_ms", imu.get("dt_p99_ms"),
                  max(limits["imu_dt_p99_floor_ms"], limits["imu_dt_p99_rate_factor"] / configured))
        else:
            failures.append("imu.configured_rate_hz: missing or invalid measurement")
        if (regular := imu.get("regular")) is not None:
            tolerance = limits["imu_rate_relative_tolerance"] * 100
            bound("imu.regular.rate_hz", regular.get("rate_hz"), 100 - tolerance, minimum=True)
            bound("imu.regular.rate_hz", regular.get("rate_hz"), 100 + tolerance)
            bound("imu.regular.dt_p99_ms", regular.get("dt_p99_ms"),
                  max(limits["imu_dt_p99_floor_ms"], limits["imu_dt_p99_rate_factor"] / 100))
    if (cam := result.get("cam", {})).get("status") == "PASS":
        bound("cam.first_frame_ms", cam.get("first_frame_ms"), limits["cam_first_frame_ms_max"])
        configured = cam.get("configured_fps")
        if finite_number(configured) and configured > 0:
            bound("cam.actual_fps", cam.get("actual_fps"), configured * limits["cam_configured_fps_ratio_min"], minimum=True)
            if finite_number(cam.get("actual_fps")):
                result["cam"] = {**cam, "configured_fps_ratio": cam["actual_fps"] / configured}
        else:
            failures.append("cam.configured_fps: missing or invalid measurement")
        bound("cam.seq_gaps", cam.get("seq_gaps"), limits["cam_seq_gaps_max"])
    if (tof := result.get("tof", {})).get("status") == "PASS":
        configured = tof.get("configured_fps")
        if finite_number(configured) and configured > 0:
            bound("tof.actual_fps", tof.get("actual_fps"), configured * limits["tof_configured_fps_ratio_min"],
                  minimum=True)
            if finite_number(tof.get("actual_fps")):
                result["tof"] = {**tof, "configured_fps_ratio": tof["actual_fps"] / configured}
        else:
            failures.append("tof.configured_fps: missing or invalid measurement")
        bound("tof.seq_gaps", tof.get("seq_gaps"), limits["tof_seq_gaps_max"])
    if (voice := result.get("voice_bench", {})).get("status") == "PASS":
        bound("voice_bench.neg_false_alarms", voice.get("neg_false_alarms"), limits["voice_neg_false_alarms_max"])
        bound("voice_bench.pos_recall", voice.get("pos_recall"), limits["voice_pos_recall_min"], minimum=True)
        bound("voice_bench.rtf", voice.get("rtf"), limits["voice_rtf_max"])
        bound("voice_bench.peak_mb", voice.get("peak_mb"), limits["voice_peak_mb_max"])

    if baseline is not None:
        comparisons = compare_baseline(result, baseline)
        result["baseline_comparison"] = comparisons
        for row in comparisons:
            if row["status"] == "FAIL" and row["metric"] != "idle_temperature.steady_c":
                failures.append(f"baseline {row['metric']}: {row['rule']} ({row['baseline']:g} -> {row['current']:g})")
    return {**result, "thresholds": limits, "passed": not failures, "failures": failures}


def remote_collection(args, source):
    ssh = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "--", args.remote]
    try:
        probe = command([*ssh, "true"], timeout=6)
        if probe.returncode:
            raise ValueError(probe.stderr.strip() or f"ssh exited {probe.returncode}")
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        raise ValueError(
            f"SSH probe failed (BatchMode=yes): {error}\n"
            "Configure key-based SSH with ssh-copy-id or add your public key to ~/.ssh/authorized_keys."
        ) from error
    options = ["resource_seconds", "imu_seconds", "cam_seconds", "voice_wavs",
               "voice_engine", "voice_thresh", "voice_boost", "voice_gain", "voice_agc", "voice_vad"]
    worker = ["python3", "-", "--on-board"]
    if args.resources_only:
        worker.append("--resources-only")
    for option in options:
        value = getattr(args, option)
        if value is not None:
            worker.extend((f"--{option.replace('_', '-')}", str(value)))
    result = subprocess.run(
        [*ssh, shlex.join(worker)], input=source.read_bytes(), capture_output=True,
        timeout=args.resource_seconds + (30 if args.resources_only else 2 * args.imu_seconds + args.cam_seconds + 2 * VOICE_TIMEOUT + 150),
    )
    if result.returncode:
        raise ValueError(f"board collector exited {result.returncode}: {result.stderr.decode('utf-8', 'replace').strip()}")
    try:
        report = json.loads(result.stdout)
    except (UnicodeError, ValueError) as error:
        raise ValueError(f"board collector did not return JSON: {error}") from error
    if not isinstance(report, dict):
        raise ValueError("board collector did not return a JSON object")
    return report


def collect_view(remote, source):
    host = remote.rsplit("@", 1)[-1].strip("[]")
    url = f"http://{f'[{host}]' if ':' in host else host}:8080"
    result = command([sys.executable, "-X", "utf8", str(source.parent.parent / "ci/view-e2e.py"), "--url", url], timeout=90)
    return {"status": "PASS" if result.returncode == 0 else "FAIL", "exit_code": result.returncode,
            "url": url, "stdout": result.stdout, "stderr": result.stderr}


def display(value):
    if value is None:
        return "—"
    return f"{value:.4g}" if finite_number(value) else str(value)


def print_report(report, file):
    meta = report.get("meta", {})
    if meta.get("status") != "FAIL":
        print(f"Board {meta.get('hostname', '?')} | kernel {meta.get('kernel', '?')} | {meta.get('package_version', '?')}"
              f" | RAM {display(meta.get('mem_total_mb'))} MB", file=file)
    print("Group | Status | Summary", file=file)
    details = {
        "selftest": (("exit_code", "exit"),),
        "resources": (("soc_temp_mean_c", "mean C"), ("soc_temp_max_c", "max C"),
                      ("mem_available_min_mb", "min available MB")),
        "idle_temperature": (("steady_c", "steady C"), ("target_c", "target below C"), ("tail_delta_c", "tail change C")),
        "active_limits": (("soc_temp_max_c", "max C"), ("mem_available_min_mb", "min available MB")),
        "imu": (("frames", "frames"), ("rate_hz", "fast Hz"), ("dt_p99_ms", "fast p99 ms"),
                ("seq_gaps", "gaps"), ("first_frame_ms", "first ms")),
        "cam": (("first_frame_ms", "first ms"), ("actual_fps", "fps"), ("configured_fps_ratio", "FPS ratio"),
                ("seq_gaps", "gaps"),
                ("returned_idle", "returned idle"), ("viewers_after", "viewers after")),
        "tof": (("actual_fps", "fps"), ("configured_fps_ratio", "FPS ratio"), ("dt_p99_ms", "p99 ms"), ("seq_gaps", "gaps"),
                ("spi_read_mean_us", "SPI mean us"), ("spi_read_p99_us", "SPI p99 us"),
                ("valid_zone_ratio", "valid zone ratio")),
        "voice_bench": (("pos_recall", "recall"), ("neg_false_alarms", "false alarms"), ("rtf", "RTF"),
                        ("peak_mb", "peak MB"), ("cpu_mean_pct", "CPU %")),
        "view_e2e": (("exit_code", "exit"), ("url", "URL")),
    }
    for group, metrics in details.items():
        if group not in report:
            continue
        values = report[group]
        description = values.get("reason") or ", ".join(
            f"{label} {display(values.get(key))}" for key, label in metrics
        )
        if group == "selftest" and "counts" in values:
            description += ", " + ", ".join(f"{key} {value}" for key, value in values["counts"].items())
        print(f"{group} | {values.get('status', 'FAIL')} | {description}", file=file)
        if group == "imu" and (regular := values.get("regular")):
            print(f"  normal | {display(regular['rate_hz'])} Hz | p99 {display(regular['dt_p99_ms'])} ms | "
                  f"first valid {display(regular['first_valid_ms'])} ms", file=file)
        if group == "resources":
            for name, service in values.get("services", {}).items():
                print(f"  {name} | {service['state']} | RSS peak {display(service.get('rss_peak_mb'))} MB, "
                      f"HWM {display(service.get('hwm_peak_mb'))} MB, CPU {display(service.get('cpu_mean_pct'))}%",
                      file=file)
            for policy, samples in values.get("cpu_policies", {}).items():
                latest = samples[-1]
                print(f"  {policy} | {display(latest['current_khz'])} kHz | {display(latest['governor'])}", file=file)
                residency = values.get("cpu_residency_pct", {}).get(policy, {})
                if residency:
                    print("  " + ", ".join(f"{freq} kHz {pct}%" for freq, pct in residency.items()), file=file)
    if "baseline_comparison" in report:
        print("\nMetric | Baseline | Current | Delta | Status", file=file)
        for row in report["baseline_comparison"]:
            line = " | ".join(display(row[key]) for key in ("metric", "baseline", "current", "delta", "status"))
            print(f"{line} ({row['reason']})" if "reason" in row else line, file=file)
    for failure in report["failures"]:
        print(f"[FAIL] {failure}", file=file)
    print(f"[{'PASS' if report['passed'] else 'FAIL'}] Board HIL benchmark", file=file)


def argument_parser():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--remote", metavar="USER@HOST", help="collect on the board through noninteractive SSH")
    mode.add_argument("--on-board", action="store_true", help=argparse.SUPPRESS)
    parser.add_argument("--resources-only", action="store_true", help="sample idle resources without active probes")
    parser.add_argument("--resource-seconds", type=int, default=10, help="resource sampling window (minimum 2 seconds)")
    parser.add_argument("--imu-seconds", type=float, default=5)
    parser.add_argument("--cam-seconds", type=float, default=5)
    parser.add_argument("--voice-wavs", default="/var/lib/microduck/bench/wavs", help="board path containing pos/ and neg/")
    parser.add_argument("--voice-engine")
    parser.add_argument("--voice-thresh", type=float)
    parser.add_argument("--voice-boost", type=float)
    parser.add_argument("--voice-gain", type=float)
    parser.add_argument("--voice-agc", type=int, choices=(0, 1))
    parser.add_argument("--voice-vad", type=int, choices=(0, 1), help="override VAD for the WAV benchmark")
    parser.add_argument("--require-imu", action="store_true")
    parser.add_argument("--require-cam", action="store_true")
    parser.add_argument("--require-tof", action="store_true")
    parser.add_argument("--require-voice-bench", action="store_true")
    parser.add_argument("--with-view-e2e", action="store_true", help="run the read-only web smoke test from this computer")
    parser.add_argument("--thresholds", help="JSON object or path to a JSON threshold override")
    parser.add_argument("--baseline", type=Path, help="JSON report from an earlier run")
    parser.add_argument("--out", type=Path, help="write the JSON report to this path")
    return parser


def report_path(path):
    path = Path(path)
    if "端侧账号.txt" in (path.name, path.resolve().name):
        raise ValueError("the credential file cannot be used as a report, baseline or threshold input")
    return path


def main(argv=None):
    parser = argument_parser()
    args = parser.parse_args(argv)
    if args.resource_seconds < 2:
        parser.error("--resource-seconds must be at least 2")
    if not all(finite_number(seconds) and seconds > 0 for seconds in (args.imu_seconds, args.cam_seconds)):
        parser.error("--imu-seconds and --cam-seconds must be finite and positive")
    if args.with_view_e2e and not args.remote:
        parser.error("--with-view-e2e requires --remote")
    if args.resources_only and (args.with_view_e2e or any(getattr(args, f"require_{name}") for name in OPTIONAL)):
        parser.error("--resources-only cannot be combined with active probe requirements or --with-view-e2e")
    if not args.remote and not sys.platform.startswith("linux"):
        parser.error("board collection requires Linux or --remote")

    try:
        if args.on_board:
            print(json.dumps(collect_board(args), allow_nan=False))
            return 0
        out = report_path(args.out) if args.out else None
        if out is not None and out.resolve().is_relative_to(VOICE_CONFIG.parent.resolve()):
            raise ValueError("report output cannot be placed under /etc/microduck")
        thresholds = None
        if args.thresholds:
            raw = (args.thresholds if args.thresholds.lstrip().startswith("{")
                   else report_path(args.thresholds).read_text(encoding="utf-8"))
            thresholds = threshold_config(json.loads(raw))
        baseline = json.loads(report_path(args.baseline).read_text(encoding="utf-8")) if args.baseline else None
        if args.baseline and not isinstance(baseline, dict):
            raise ValueError("baseline must be a JSON report object")
        source = Path(__file__).resolve()
        report = remote_collection(args, source) if args.remote else collect_board(args)
        if args.with_view_e2e:
            report["view_e2e"] = run_probe(collect_view, args.remote, source)
        required = [group for group in OPTIONAL if getattr(args, f"require_{group}")]
        report = evaluate_report(report, thresholds, baseline, required=required)
        if out is None and args.remote:
            out = source.parent / "results" / f"{datetime.now():%Y%m%d-%H%M%S}.json"
        data = json.dumps(report, ensure_ascii=False, allow_nan=False, indent=2) + "\n"
        if out is None:
            print_report(report, sys.stderr)
            print(data, end="")
        else:
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_text(data, encoding="utf-8", newline="\n")
            print_report(report, sys.stdout)
            print(f"Report: {out}")
        return int(not report["passed"])
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"[FAIL] {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
