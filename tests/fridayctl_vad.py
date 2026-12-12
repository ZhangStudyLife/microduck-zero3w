"""Exercise the installed CLI protocol without a microphone or speech model."""
import json
import socket
import subprocess
import sys
import tempfile
from pathlib import Path


def run(command, messages):
    with tempfile.TemporaryDirectory() as tmp, socket.socket(socket.AF_UNIX) as server:
        path = str(Path(tmp) / "voice.sock")
        server.bind(path)
        server.listen(1)
        server.settimeout(4)
        with subprocess.Popen([sys.argv[1], command, "--sock", path], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, encoding="utf-8") as proc:
            client, _ = server.accept()
            with client:
                data = b"".join(json.dumps(m, separators=(",", ":")).encode() + b"\n" for m in messages)
                client.sendall(data[:10])
                client.sendall(data[10:])
            out, err = proc.communicate(timeout=4)
            return proc.returncode, out, err


quiet = dict(ev="telemetry", vad_state="sleep", vad_dbfs=-55, vad_noise_dbfs=-56,
             vad_ratio=1.12, vad_remaining_ms=0, vad_triggers=0, kws_frames=0)
stream = [dict(ev="state", v="IDLE"), quiet,
          dict(quiet, vad_state="active", vad_triggers=1, kws_frames=3),
          dict(quiet, vad_state="hangover", vad_remaining_ms=500, vad_triggers=1, kws_frames=5),
          dict(quiet, vad_state="suspended", vad_ratio=None, vad_dbfs=None, vad_noise_dbfs=None, kws_frames=5)]
code, output, error = run("vad", stream)
assert code == 0 and not error and "\x1b" not in output
header, sleep, active, hold, paused = output.splitlines()
assert "底噪" in header and "休眠" in sleep and "1.12x" in sleep
assert "检测到声音" in active and "处理中" in active and "1 次" in active
assert "延迟休眠" in hold and "500ms" in hold
assert "暂停检测" in paused and "--" in paused and "未处理" in paused
code, output, error = run("watch", stream)
assert code == 0 and [json.loads(line) for line in output.splitlines()] == stream
code, output, error = run("vad", [dict(ev="telemetry", state="IDLE")])
assert code == 1 and "未提供 VAD" in error
