import array
import binascii
from contextlib import redirect_stdout
import copy
import importlib.util
import io
import json
from pathlib import Path
import re
import shlex
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "tools/board/hil_bench.py"
SPEC = importlib.util.spec_from_file_location("hil_bench", SOURCE)
hil = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(hil)

POSITIVE = """FILE=/bench/pos/quiet sample.wav DUR_MS=2000 HITS=2 FIRST_MS=400 PEAK=0.940 KW=Hey Friday INF_MS=400.0 RTF=0.2000
FILE=/bench/pos/normal.wav DUR_MS=2000 HITS=1 FIRST_MS=800 PEAK=0.790 KW=天猫精灵 INF_MS=400.0 RTF=0.2000
FILE=/bench/pos/missed.wav DUR_MS=2000 HITS=0 FIRST_MS=-1 PEAK=0.110 KW=- INF_MS=400.0 RTF=0.2000
SUMMARY engine=sherpa-zhen-c16-int8 agc=1 gain=16 thresh=0.2 cons=3 files=3 hit_files=2 total_hits=3 total_dur_s=6.00 total_inf_s=1.200 rtf=0.2000 peak_mb=54.70
"""
NEGATIVE = """FILE=/bench/neg/noise.wav DUR_MS=5000 HITS=0 FIRST_MS=-1 PEAK=0.020 KW=- INF_MS=1400.0 RTF=0.2800
FILE=/bench/neg/confusable.wav DUR_MS=5000 HITS=1 FIRST_MS=2200 PEAK=0.730 KW=Hey Friday INF_MS=1400.0 RTF=0.2800
SUMMARY engine=sherpa-zhen-c16-int8 agc=1 gain=16 thresh=0.2 cons=3 files=2 hit_files=1 total_hits=1 total_dur_s=10.00 total_inf_s=2.800 rtf=0.2800 peak_mb=58.25
"""


def stat_line(user=1234, system=567, started=9876):
    fields = {3: "S", 14: str(user), 15: str(system), 22: str(started)}
    return "123 (microduck (v) worker)) " + " ".join(fields.get(index, "0") for index in range(3, 53))


def imu_packet(seq, stamp):
    body = struct.pack("<BBIIBB3f", 1, 18, seq, 1000, 1, 1, 1.5, -2, 3)
    return struct.pack("<Q", stamp) + b"\xa5\x5a" + body + struct.pack("<H", binascii.crc_hqx(body, 0xffff))


def cam_packet(seq, stamp, flags):
    slot = seq % 8
    return struct.pack("<QQIIIIHHI", seq, stamp, slot, slot * 524288, 1024, flags, 1280, 720, 1)


def tof_packet(seq, stamp, spi, valid):
    header = hil.TOF_FRAME.pack(0x464F544D, 1, 64, seq % 255, stamp, seq, spi, 100, 800, valid)
    data = header + bytes(hil.TOF_PACKET_SIZE - len(header) - 4)
    return data + struct.pack("<I", binascii.crc32(data))


def healthy_report():
    services = {name: {"state": "active", "rss_peak_mb": 10, "cpu_mean_pct": 5} for name in hil.SERVICES}
    services["microduck-voice"].update(rss_peak_mb=60, cpu_mean_pct=23)
    services["microduck-control"] = {"state": "inactive", "pid": 0}
    services["microduck-tof"].update(rss_peak_mb=6, cpu_mean_pct=0.8)
    return {
        "meta": {"hostname": "radxa-zero3"},
        "selftest": {"status": "PASS", "exit_code": 0},
        "resources": {"status": "PASS", "soc_temp_max_c": 73, "mem_available_min_mb": 290, "services": services},
        "imu": {"status": "PASS", "seq_gaps": 0, "configured_rate_hz": 1000, "rate_hz": 992, "dt_p99_ms": 1.5,
                "regular": {"rate_hz": 100, "dt_p99_ms": 10.5, "first_valid_ms": 12}},
        "cam": {"status": "PASS", "seq_gaps": 0, "first_frame_ms": 320, "configured_fps": 20, "actual_fps": 20},
        "tof": {"status": "PASS", "seq_gaps": 0, "configured_fps": 15, "actual_fps": 14.8},
        "voice_bench": {"status": "PASS", "neg_false_alarms": 0, "pos_recall": 0.98, "rtf": 0.2, "peak_mb": 55},
    }


class ParserTests(unittest.TestCase):
    def test_socket_paths_match_paths_hpp(self):
        source = (ROOT / "libs/ipc/include/microduck/ipc/paths.hpp").read_text(encoding="utf-8")
        paths = dict(re.findall(r'\b(\w+_SOCK)\[\]\s*=\s*"([^"]+)"', source))
        expected = {name: paths[name] for name in (
            "CAM_STATE_SOCK", "CAM_STREAM_SOCK", "IMU_STATE_SOCK", "IMU_FAST_SOCK", "TOF_STATE_SOCK", "TOF_FAST_SOCK",
        )}
        actual = {name: value for name, value in vars(hil).items()
                  if isinstance(value, str) and value.startswith("/run/microduck/")}
        self.assertEqual(actual, expected)

    def test_voice_summary_weighted_metrics(self):
        positive = hil.parse_voice_bench(POSITIVE)
        negative = hil.parse_voice_bench(NEGATIVE)
        report = hil.voice_statistics(positive, negative)
        self.assertEqual(positive["samples"][0]["path"], "/bench/pos/quiet sample.wav")
        self.assertEqual((report["pos_files"], report["pos_hits"], report["pos_recall"]), (3, 2, 2 / 3))
        self.assertEqual(report["pos_mean_first_ms"], 600)
        self.assertEqual((report["neg_files"], report["neg_false_alarms"], report["neg_dur_s"]), (2, 1, 10))
        self.assertEqual(report["fa_per_hour"], 360)
        self.assertAlmostEqual(report["rtf"], 0.25)
        self.assertEqual(report["peak_mb"], 58.25)

    def test_voice_requires_consistent_summary(self):
        with self.assertRaisesRegex(ValueError, "missing fridayd SUMMARY"):
            hil.parse_voice_bench("\n".join(POSITIVE.splitlines()[:-1]))
        with self.assertRaisesRegex(ValueError, "inconsistent fridayd FILE and SUMMARY"):
            hil.parse_voice_bench(POSITIVE.replace("hit_files=2", "hit_files=3"))
        with self.assertRaisesRegex(ValueError, "inconsistent fridayd FILE and SUMMARY"):
            hil.parse_voice_bench(POSITIVE.replace("rtf=0.2000", "rtf=NaN"))

    def test_procfs_and_temperature_parsing(self):
        self.assertEqual(hil.parse_process_stat(stat_line()), (1234, 567, 9876))
        self.assertEqual(hil.parse_process_status("Name:\tfridayd\nVmHWM:\t61440 kB\nVmRSS:\t51200 kB\n"),
                         {"rss_mb": 50, "hwm_mb": 60})
        self.assertEqual(hil.parse_meminfo("MemTotal: 1048576 kB\nMemFree: 1024 kB\nMemAvailable: 204800 kB\n"),
                         {"mem_total_mb": 1024, "mem_available_mb": 200})
        with self.assertRaisesRegex(ValueError, "missing procfs fields: MemAvailable"):
            hil.parse_meminfo("MemTotal: 1024 kB\n")
        with self.assertRaisesRegex(ValueError, "incomplete"):
            hil.parse_process_stat("42 (short) S")
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for name, label, raw in (("thermal_zone0", "soc-thermal", "76500"), ("thermal_zone1", "gpu", "70000")):
                target = root / name
                target.mkdir()
                (target / "type").write_text(label + "\n", encoding="utf-8")
                (target / "temp").write_text(raw + "\n", encoding="utf-8")
            self.assertEqual(hil.read_temperatures(root), {
                "thermal_zone0": {"type": "soc-thermal", "temp_c": 76.5},
                "thermal_zone1": {"type": "gpu", "temp_c": 70},
            })
            broken = root / "thermal_zone2"
            broken.mkdir()
            (broken / "temp").write_text("not-a-number\n", encoding="utf-8")
            self.assertEqual(hil.read_temperatures(root), {
                "thermal_zone0": {"type": "soc-thermal", "temp_c": 76.5},
                "thermal_zone1": {"type": "gpu", "temp_c": 70},
            })
        with tempfile.TemporaryDirectory() as empty, self.assertRaisesRegex(ValueError, "no readable thermal zones"):
            hil.read_temperatures(Path(empty))
        self.assertEqual(hil.parse_unit_state("130\nactive\n"), {"state": "active", "pid": 130})
        self.assertEqual(hil.parse_unit_state("inactive\n0\n"), {"state": "inactive", "pid": 0})

    def test_imu_statistics_rate_jitter_and_uint32_wrap(self):
        packets = [imu_packet(seq, 3_000_000 + offset * 1_000_000)
                   for offset, seq in enumerate((2**32 - 2, 2**32 - 1, 0, 1))]
        stats = hil.imu_statistics(packets)
        self.assertEqual(stats, {
            "frames": 4, "duration_s": 0.003, "rate_hz": 1000, "seq_gaps": 0,
            "dt_p50_ms": 1, "dt_p95_ms": 1, "dt_p99_ms": 1, "dt_max_ms": 1,
        })
        damaged = hil.imu_statistics([imu_packet(11, 3_000_000), imu_packet(13, 4_000_000),
                                      imu_packet(12, 5_000_000), imu_packet(13, 25_000_000)])
        self.assertEqual(damaged["seq_gaps"], 2)
        self.assertEqual(damaged["dt_p50_ms"], 1)
        self.assertAlmostEqual(damaged["dt_p99_ms"], 19.62)
        self.assertEqual(damaged["dt_max_ms"], 20)
        self.assertAlmostEqual(damaged["rate_hz"], 3 / 0.022)
        with self.assertRaisesRegex(ValueError, "invalid AT32"):
            hil.parse_imu_frame(packets[0][:-1])
        with self.assertRaisesRegex(ValueError, "timestamps did not increase"):
            hil.imu_statistics([packets[0], packets[0]])

    def test_cpu_residency(self):
        with tempfile.TemporaryDirectory() as directory:
            policy = Path(directory)
            self.assertEqual(hil.time_in_state(policy), {})
            (policy / "stats").mkdir()
            stats = policy / "stats/time_in_state"
            stats.write_text("408000 40\n1800000 60\n", encoding="utf-8")
            before = hil.time_in_state(policy)
            after = {408000: 70, 1800000: 70}
            self.assertEqual(hil.residency_percent(before, after), {"408000": 75, "1800000": 25})
            for invalid in (before, {}, {408000: 0, 1800000: 120}):
                self.assertEqual(hil.residency_percent(before, invalid), {})

    def test_cpu_policy(self):
        with tempfile.TemporaryDirectory() as directory:
            policy = Path(directory)
            (policy / "scaling_cur_freq").write_text("1800000\n", encoding="utf-8")
            (policy / "scaling_governor").write_text("ondemand\n", encoding="utf-8")
            self.assertEqual(hil.read_cpu_policy(policy), {"current_khz": 1800000, "governor": "ondemand"})
            (policy / "scaling_cur_freq").write_text("unavailable\n", encoding="utf-8")
            (policy / "scaling_governor").unlink()
            self.assertEqual(hil.read_cpu_policy(policy), {"current_khz": None, "governor": None})

    def test_imu_regular_publication_timing(self):
        def packet(seq, stamp_ms, valid=True, online=True):
            return json.dumps({"seq": seq, "valid": valid, "online": online}), stamp_ms * 1_000_000

        samples = [packet(0, 2, valid=False), packet(102, 11), packet(112, 21), packet(122, 31)]
        regular = hil.imu_state_statistics(samples, 1_000_000)
        self.assertEqual((regular["frames"], regular["rate_hz"], regular["dt_p99_ms"]), (3, 100, 10))
        self.assertEqual(regular["first_valid_ms"], 10)
        self.assertNotIn("seq_gaps", regular)
        with self.assertRaisesRegex(ValueError, "went offline"):
            hil.imu_state_statistics(samples + [packet(0, 41, valid=False, online=False)], 0)

    def test_cam_statistics_timing_sequence_and_flags(self):
        packets = [cam_packet(10, 1_000_000_000, 1), cam_packet(11, 1_050_000_000, 2),
                   cam_packet(12, 1_100_000_000, 5), cam_packet(14, 1_200_000_000, 0)]
        report = hil.cam_statistics(packets, 530.25)
        self.assertEqual(report["first_frame_ms"], 530.25)
        self.assertEqual((report["frames"], report["width"], report["height"]), (4, 1280, 720))
        self.assertEqual((report["actual_fps"], report["seq_gaps"]), (15, 1))
        self.assertAlmostEqual(report["frame_dt_p99_ms"], 99)
        self.assertEqual(report["flags_summary"], {"keyframe": 2, "mjpeg": 1, "h265": 1})
        with self.assertRaisesRegex(ValueError, "CamFrameDesc size"):
            hil.parse_cam_frame(b"\0" * 39)

    def test_cam_handshake_closes_memfd_on_success_and_bad_version(self):
        client = Mock()
        with patch.multiple(hil.socket, SCM_RIGHTS=1, MSG_TRUNC=32, MSG_CTRUNC=8,
                            CMSG_SPACE=Mock(return_value=24), create=True), patch.object(hil.os, "close") as close:
            rights = [(hil.socket.SOL_SOCKET, hil.socket.SCM_RIGHTS, array.array("i", [12]).tobytes())]
            client.recvmsg.return_value = (hil.CAM_INIT.pack(*hil.CAM_PROTOCOL), rights, 0, None)
            hil.receive_cam_init(client)
            close.assert_called_once_with(12)
            close.reset_mock()
            client.recvmsg.return_value = (hil.CAM_INIT.pack(0x4D43414D, 1, 8, 524288), rights, 0, None)
            with self.assertRaisesRegex(ValueError, "unsupported camera stream protocol"):
                hil.receive_cam_init(client)
            close.assert_called_once_with(12)

    def test_selftest_counts_stderr_and_nonzero_exit(self):
        result = subprocess.CompletedProcess([], 1, "OK cam streaming\nSKIP IMU offline\n", "FAIL groups\n")
        report = hil.parse_selftest(result)
        self.assertEqual(report["exit_code"], 1)
        self.assertEqual(report["status"], "FAIL")
        self.assertEqual(report["counts"], {"OK": 1, "SKIP": 1, "FAIL": 1})


class GateTests(unittest.TestCase):
    def test_healthy_report_passes(self):
        report = hil.evaluate_report(healthy_report())
        self.assertIs(report["passed"], True)
        self.assertEqual(report["failures"], [])

    def test_hard_limits_and_exact_messages(self):
        cases = [
            (("resources", "soc_temp_max_c"), 79.5, "resources.soc_temp_max_c: 79.5 > 78"),
            (("resources", "soc_temp_max_c"), 78, "resources.soc_temp_max_c: 78 must be < 78"),
            (("resources", "mem_available_min_mb"), 170, "resources.mem_available_min_mb: 170 < 180"),
            (("resources", "services", "microduck-voice", "rss_peak_mb"), 102,
             "resources.microduck-voice.rss_peak_mb: 102 > 95"),
            (("resources", "services", "microduck-voice", "cpu_mean_pct"), 36,
             "resources.microduck-voice.cpu_mean_pct: 36 > 35"),
            (("imu", "seq_gaps"), 2, "imu.seq_gaps: 2 > 0"),
            (("imu", "rate_hz"), 910, "imu.rate_hz: 910 < 920"),
            (("imu", "dt_p99_ms"), 5.1, "imu.dt_p99_ms: 5.1 > 5"),
            (("imu", "regular", "rate_hz"), 91, "imu.regular.rate_hz: 91 < 92"),
            (("cam", "first_frame_ms"), 3200, "cam.first_frame_ms: 3200 > 3000"),
            (("cam", "actual_fps"), 16.9, "cam.actual_fps: 16.9 < 17"),
            (("cam", "seq_gaps"), 1, "cam.seq_gaps: 1 > 0"),
            (("resources", "services", "microduck-tof", "rss_peak_mb"), 25,
             "resources.microduck-tof.rss_peak_mb: 25 > 24"),
            (("resources", "services", "microduck-tof", "cpu_mean_pct"), 3.1,
             "resources.microduck-tof.cpu_mean_pct: 3.1 > 3"),
            (("tof", "actual_fps"), 13.4, "tof.actual_fps: 13.4 < 13.5"),
            (("tof", "seq_gaps"), 1, "tof.seq_gaps: 1 > 0"),
            (("voice_bench", "neg_false_alarms"), 1, "voice_bench.neg_false_alarms: 1 > 0"),
            (("voice_bench", "pos_recall"), 0.89, "voice_bench.pos_recall: 0.89 < 0.9"),
            (("voice_bench", "rtf"), 0.29, "voice_bench.rtf: 0.29 > 0.28"),
            (("voice_bench", "peak_mb"), 76, "voice_bench.peak_mb: 76 > 75"),
        ]
        for path, value, reason in cases:
            with self.subTest(path=path):
                report = healthy_report()
                field = report
                for part in path[:-1]:
                    field = field[part]
                field[path[-1]] = value
                result = hil.evaluate_report(report)
                self.assertIs(result["passed"], False)
                self.assertIn(reason, result["failures"])

    def test_baseline_regressions(self):
        baseline = healthy_report()
        report = copy.deepcopy(baseline)
        report["resources"]["services"]["microduck-voice"]["rss_peak_mb"] = 75
        report["voice_bench"].update(rtf=0.24, pos_recall=0.92, neg_false_alarms=1)
        report["imu"]["dt_p99_ms"] = 2.7
        report["cam"]["actual_fps"] = 17.9
        result = hil.evaluate_report(report, baseline=baseline)
        self.assertFalse(result["passed"])
        failed = {row["metric"] for row in result["baseline_comparison"] if row["status"] == "FAIL"}
        self.assertEqual(failed, {"resources.microduck-voice.rss_peak_mb", "voice_bench.rtf", "voice_bench.pos_recall",
                                  "voice_bench.neg_false_alarms", "imu.dt_p99_ms", "cam.actual_fps"})
        self.assertIn("baseline resources.microduck-voice.rss_peak_mb: RSS increased by more than 20% and 5 MB (60 -> 75)",
                      result["failures"])
        self.assertIn("baseline voice_bench.rtf: voice throughput below 90% of baseline (0.2 -> 0.24)",
                      result["failures"])

    def test_baseline_relative_edges_and_missing_active_metric(self):
        baseline = healthy_report()
        report = copy.deepcopy(baseline)
        # Above the RSS percentage threshold, but equal to the absolute floor.
        baseline["resources"]["services"]["microduck-cam"]["rss_peak_mb"] = 15
        report["resources"]["services"]["microduck-cam"]["rss_peak_mb"] = 20
        report["resources"]["services"]["microduck-voice"]["rss_peak_mb"] = 72
        baseline["voice_bench"]["rtf"] = 0.18
        report["voice_bench"].update(rtf=0.2, pos_recall=0.98)
        report["cam"]["actual_fps"] = 18
        self.assertTrue(hil.evaluate_report(report, baseline=baseline)["passed"])
        del report["resources"]["services"]["microduck-voice"]["rss_peak_mb"]
        self.assertIn("resources.microduck-voice.rss_peak_mb: missing or invalid measurement",
                      hil.evaluate_report(report)["failures"])

    def test_imu_p99_must_not_increase_on_either_socket(self):
        baseline = healthy_report()
        report = copy.deepcopy(baseline)
        report["imu"]["dt_p99_ms"] += 0.1
        report["imu"]["regular"]["dt_p99_ms"] += 0.1
        failures = hil.evaluate_report(report, baseline=baseline)["failures"]
        self.assertIn("baseline imu.dt_p99_ms: IMU fast p99 increased (1.5 -> 1.6)", failures)
        self.assertIn("baseline imu.regular.dt_p99_ms: IMU regular p99 increased (10.5 -> 10.6)", failures)

    def test_active_throughput_and_comparable_settings(self):
        baseline = healthy_report()
        baseline["imu"]["rate_hz"] = 1040
        baseline["voice_bench"]["corpus_sha256"] = [["positive"], ["negative"]]
        report = copy.deepcopy(baseline)
        report["imu"]["rate_hz"] = 935
        report["voice_bench"].update(pos_recall=0.97, corpus_sha256=[["other"], ["negative"]])
        report["cam"]["configured_fps"] = 15
        report["cam"]["actual_fps"] = 15
        rows = {row["metric"]: row for row in hil.compare_baseline(report, baseline)}
        self.assertEqual(rows["imu.rate_hz"]["status"], "FAIL")
        self.assertEqual(rows["voice_bench.pos_recall"]["reason"], "different corpus_sha256")
        self.assertEqual(rows["cam.actual_fps"]["reason"], "different configured_fps")
        report["voice_bench"]["corpus_sha256"] = baseline["voice_bench"]["corpus_sha256"]
        self.assertIn("baseline voice_bench.pos_recall: recall dropped below baseline (0.98 -> 0.97)",
                      hil.evaluate_report(report, baseline=baseline)["failures"])

    def test_idle_temperature_uses_tail_and_requires_full_idle_window(self):
        full = healthy_report()
        self.assertEqual(hil.evaluate_report(full)["idle_temperature"]["status"], "SKIP")
        report = {field: full[field] for field in ("meta", "resources")}
        report["resources"].update(workload="idle", duration_s=600, soc_samples_c=[65] * 481 + [59] * 120)
        measured = hil.evaluate_report(report)
        self.assertTrue(measured["passed"])
        self.assertEqual(measured["idle_temperature"], {"status": "PASS", "target_c": 60, "steady_c": 59,
                                                        "tail_samples": 120, "tail_delta_c": 0})
        report["resources"]["soc_samples_c"][-120:] = [59] * 60 + [61] * 60
        result = hil.evaluate_report(report, baseline=measured)
        self.assertFalse(result["passed"])
        self.assertEqual(result["idle_temperature"]["tail_delta_c"], 2)
        self.assertIn("idle_temperature.steady_c: 60 must be < 60", result["failures"])
        self.assertEqual(result["baseline_comparison"][0]["delta"], 1)
        report["resources"]["duration_s"] = 10
        self.assertEqual(hil.evaluate_report(report)["idle_temperature"]["status"], "SKIP")

    def test_active_thermal_and_memory_limits(self):
        report = healthy_report()
        report["active_limits"] = {"status": "PASS", "soc_temp_max_c": 78, "mem_available_min_mb": 179}
        self.assertEqual(hil.evaluate_report(report)["failures"], [
            "active_limits.soc_temp_max_c: 78 must be < 78", "active_limits.mem_available_min_mb: 179 < 180",
        ])

    def test_optional_hardware_and_wav_skips(self):
        report = healthy_report()
        for group in hil.OPTIONAL:
            report[group] = {"status": "SKIP", "reason": "hardware offline"}
        self.assertTrue(hil.evaluate_report(report)["passed"])
        required = hil.evaluate_report(report, required=hil.OPTIONAL)
        self.assertFalse(required["passed"])
        for group in hil.OPTIONAL:
            self.assertEqual(required[group]["status"], "FAIL")
            self.assertIn(f"{group}: required but unavailable (hardware offline)", required["failures"])
            self.assertEqual(report[group]["status"], "SKIP")

    def test_threshold_overrides_and_e2e_failure(self):
        result = hil.evaluate_report(healthy_report(), {"service_rss_max_mb": {"microduck-voice": 59}})
        self.assertFalse(result["passed"])
        self.assertEqual(result["thresholds"]["service_rss_max_mb"]["microduck-view"], 64)
        self.assertIn("resources.microduck-voice.rss_peak_mb: 60 > 59", result["failures"])
        with self.assertRaisesRegex(ValueError, "unknown threshold"):
            hil.evaluate_report(healthy_report(), {"typo": 80})
        with self.assertRaisesRegex(ValueError, "finite nonnegative"):
            hil.evaluate_report(healthy_report(), {"soc_temp_max_c": float("nan")})
        report = healthy_report()
        report["view_e2e"] = {"status": "FAIL", "exit_code": 1}
        self.assertIn("view_e2e: exit 1", hil.evaluate_report(report)["failures"])


class CollectionTests(unittest.TestCase):
    def test_remote_streams_source_with_noninteractive_ssh(self):
        args = hil.argument_parser().parse_args(["--remote", "radxa@example.test", "--voice-wavs", "/tmp/safe wavs"])
        wire = json.dumps(healthy_report()).encode()
        with patch.object(hil, "command", return_value=subprocess.CompletedProcess([], 0, "", "")) as probe, patch.object(
            hil.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, wire, b"")
        ) as ssh:
            self.assertEqual(hil.remote_collection(args, SOURCE), healthy_report())
        prefix = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "--", "radxa@example.test"]
        probe.assert_called_once_with([*prefix, "true"], timeout=6)
        sent = ssh.call_args.args[0]
        self.assertEqual(sent[:-1], prefix)
        remote = shlex.split(sent[-1])
        self.assertEqual(remote[:3], ["python3", "-", "--on-board"])
        self.assertEqual(remote[remote.index("--voice-wavs") + 1], "/tmp/safe wavs")
        self.assertEqual(ssh.call_args.kwargs["input"], SOURCE.read_bytes())

    def test_failed_ssh_does_not_send_source(self):
        args = hil.argument_parser().parse_args(["--remote", "radxa@192.0.2.1"])
        with patch.object(hil, "command", side_effect=subprocess.TimeoutExpired("ssh", 6)), patch.object(
            hil.subprocess, "run"
        ) as ssh, self.assertRaisesRegex(ValueError, "ssh-copy-id"):
            hil.remote_collection(args, SOURCE)
        ssh.assert_not_called()

    def test_resources_only_does_not_start_active_probes(self):
        args = hil.argument_parser().parse_args(["--on-board", "--resources-only", "--resource-seconds", "600"])
        report = healthy_report()
        with patch.multiple(hil, collect_meta=Mock(return_value=report["meta"]),
                            collect_resources=Mock(return_value=report["resources"]),
                            collect_selftest=Mock(), measure_tof=Mock(), collect_imu=Mock(),
                            collect_cam=Mock(), collect_voice=Mock()):
            self.assertEqual(hil.collect_board(args), {"meta": report["meta"],
                             "resources": {**report["resources"], "workload": "idle"}})
            hil.collect_resources.assert_called_once_with(600)
            for name in ("collect_selftest", "measure_tof", "collect_imu", "collect_cam", "collect_voice"):
                getattr(hil, name).assert_not_called()

    def test_resources_only_ssh_forwards_mode_and_uses_shorter_timeout(self):
        args = hil.argument_parser().parse_args(["--remote", "radxa@example.test", "--resources-only"])
        result = subprocess.CompletedProcess([], 0, b"{}", b"")
        with patch.object(hil, "command", return_value=result), patch.object(hil.subprocess, "run", return_value=result) as ssh:
            hil.remote_collection(args, SOURCE)
        self.assertIn("--resources-only", shlex.split(ssh.call_args.args[0][-1]))
        self.assertEqual(ssh.call_args.kwargs["timeout"], 40)

    def test_active_limits_sample_after_the_last_probe(self):
        done = Mock()
        done.is_set.side_effect = [False, True]
        with patch.object(hil, "read_temperatures", side_effect=[
            {"soc": {"type": "soc-thermal", "temp_c": 62}}, {"soc": {"type": "soc-thermal", "temp_c": 71}},
        ]), patch.object(Path, "read_text", side_effect=[
            "MemTotal: 1048576 kB\nMemAvailable: 307200 kB\n",
            "MemTotal: 1048576 kB\nMemAvailable: 256000 kB\n",
        ]):
            limits = hil.collect_active_limits(done)
        done.wait.assert_called_once_with(1)
        self.assertEqual(limits, {"status": "PASS", "samples": 2, "soc_temp_max_c": 71, "mem_available_min_mb": 250})

    def test_optional_probes_distinguish_offline_and_protocol_failure(self):
        with patch.object(hil, "read_state", side_effect=TimeoutError):
            self.assertEqual(hil.collect_imu(2), {"status": "SKIP", "reason": "hardware offline"})
        state = {"online": True, "state": "idle", "fps": 20}
        with patch.object(hil, "read_state", side_effect=[state, {"state": "offline"}]), patch.object(
            hil.socket, "socket"
        ), patch.multiple(hil.socket, AF_UNIX=1, SOCK_SEQPACKET=5, create=True), patch.object(
            hil, "receive_cam_init", side_effect=ConnectionError
        ):
            self.assertEqual(hil.collect_cam(2), {"status": "SKIP", "reason": "hardware offline"})
        with patch.object(hil, "read_state", return_value={"online": True, "status": {"rate": 0}}):
            self.assertEqual(hil.run_probe(hil.collect_imu, 2)["status"], "FAIL")

    def test_measure_tof_stream_and_detached_sensor(self):
        state = {"online": True, "valid": True, "state": "ranging", "resolution": 64, "freq_hz": 15}
        packets = [tof_packet(10, 100000000, 2010, 59), tof_packet(11, 167000000, 2160, 61),
                   tof_packet(13, 234000000, 2200, 60)]
        with patch.multiple(hil.socket, AF_UNIX=1, SOCK_SEQPACKET=5, create=True), patch.object(
            hil.socket, "socket"
        ) as create_socket, patch.object(hil, "receive_stream", return_value=iter(packets)), patch.object(
            hil, "read_state", return_value=state
        ):
            client = create_socket.return_value.__enter__.return_value
            client.recv.return_value = json.dumps(state).encode()
            result = hil.measure_tof(2)
            self.assertEqual(result["status"], "PASS")
            self.assertEqual((result["frames"], result["seq_gaps"], result["dt_p99_ms"]), (3, 1, 67.0))
            self.assertAlmostEqual(result["actual_fps"], 2 / 0.134)
            self.assertAlmostEqual(result["spi_read_mean_us"], 6370 / 3)
            self.assertAlmostEqual(result["spi_read_p99_us"], 2199.2)
            self.assertAlmostEqual(result["valid_zone_ratio"], 60 / 64)
            client.recv.return_value = b'{"state":"sleeping","error":"-"}'
            self.assertEqual(hil.measure_tof(2), {"status": "SKIP", "reason": "ToF sensor detached"})
        with self.assertRaisesRegex(ValueError, "checksum"):
            hil.parse_tof_frame(packets[0][:-1] + bytes([packets[0][-1] ^ 1]))
        with self.assertRaisesRegex(ValueError, "length"):
            hil.parse_tof_frame(packets[1][:-1])

    def test_resource_window_uses_elapsed_ticks_and_inactive_unit(self):
        clock = [0.0]

        def sleep(seconds):
            clock[0] += seconds

        def proc(path, **_kwargs):
            if path == Path("/proc/meminfo"):
                return f"MemTotal: 1048576 kB\nMemAvailable: {int(300 - clock[0]) * 1024} kB\n"
            if path.name == "stat":
                return stat_line(user=int(clock[0] * 20), system=int(clock[0] * 10))
            return f"VmRSS: {int(60 + clock[0]) * 1024} kB\nVmHWM: 73728 kB\n"

        def def_service(argv):
            state = "130\nactive\n" if argv[-1] == "microduck-voice.service" else "0\ninactive\n"
            return subprocess.CompletedProcess(argv, 0, state, "")

        with patch.object(hil, "command", side_effect=def_service), patch.object(Path, "read_text", autospec=True,
             side_effect=proc), patch.object(hil, "read_temperatures", side_effect=lambda: {
                 "thermal_zone0": {"type": "soc-thermal", "temp_c": 71 + clock[0]},
                 "thermal_zone1": {"type": "gpu-thermal", "temp_c": 76},
             }), patch.object(hil.os, "sysconf", return_value=100, create=True), patch.object(
                 hil.time, "monotonic", side_effect=lambda: clock[0]
             ), patch.object(hil.time, "sleep", side_effect=sleep):
            report = hil.collect_resources(2)
        self.assertEqual(report["status"], "PASS")
        self.assertEqual((report["samples"], report["duration_s"], report["soc_samples_c"]), (3, 2, [71, 72, 73]))
        self.assertEqual((report["soc_temp_mean_c"], report["soc_temp_max_c"], report["mem_available_min_mb"]), (72, 73, 298))
        voice = report["services"]["microduck-voice"]
        self.assertEqual((voice["cpu_mean_pct"], voice["rss_peak_mb"], voice["hwm_peak_mb"]), (30, 62, 72))
        self.assertEqual(report["services"]["microduck-control"], {"state": "inactive", "pid": 0})

    def test_voice_uses_existing_bench_with_one_thread(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            for group, count in (("pos", 3), ("neg", 2)):
                (root / group).mkdir()
                for index in range(count):
                    (root / group / f"sample {index}.wav").touch()
            config = root / "voice.conf"
            config.write_text('{"kws_engine":"sherpa-zhen-c16-int8","threads":4,"gain":24,"agc":true}', encoding="utf-8")
            args = hil.argument_parser().parse_args(["--voice-wavs", str(root), "--voice-agc", "0"])
            runs = [subprocess.CompletedProcess([], 0, text, "") for text in (POSITIVE, NEGATIVE)]
            with patch.object(hil, "VOICE_CONFIG", config), patch.object(hil, "command", side_effect=runs) as command:
                report = hil.collect_voice(args)
            self.assertEqual(report["settings"]["threads"], 1)
            self.assertEqual(report["settings"]["gain"], 24)
            self.assertEqual(report["settings"]["agc"], 0)
            self.assertEqual(report["neg_false_alarms"], 1)
            for group, call in zip(("pos", "neg"), command.call_args_list, strict=True):
                argv = call.args[0]
                self.assertEqual(argv[:3], [hil.FRIDAYD, "bench", "sherpa-zhen-c16-int8"])
                index = argv.index("--threads")
                self.assertEqual(argv[index + 1], "1")
                self.assertEqual([Path(path) for path in argv[index + 2:]], sorted((root / group).glob("*.wav")))

    def test_remote_report_merges_view_and_persists_failed_gate(self):
        with tempfile.TemporaryDirectory() as temp:
            output = Path(temp) / "result.json"
            baseline = Path(temp) / "baseline.json"
            baseline.write_text(json.dumps(healthy_report()), encoding="utf-8")
            view = {"status": "FAIL", "exit_code": 2, "stdout": "failed browser", "stderr": ""}
            console = io.StringIO()
            with patch.object(hil, "remote_collection", return_value=healthy_report()), patch.object(
                hil, "collect_view", return_value=view
            ) as smoke, redirect_stdout(console):
                status = hil.main(["--remote", "radxa@example.test", "--with-view-e2e",
                                   "--out", str(output), "--baseline", str(baseline)])
            smoke.assert_called_once_with("radxa@example.test", SOURCE)
            report = json.loads(output.read_text(encoding="utf-8"))
            self.assertEqual(status, 1)
            self.assertFalse(report["passed"])
            self.assertEqual(report["view_e2e"], view)
            self.assertEqual(report["failures"], ["view_e2e: exit 2"])
            self.assertIn("Metric | Baseline | Current | Delta | Status", console.getvalue())


if __name__ == "__main__":
    unittest.main()
