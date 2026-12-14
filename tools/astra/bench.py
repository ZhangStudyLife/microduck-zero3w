"""PTY + IMU socket integration test. No physical bus. Run on native Linux ARM64."""
import binascii
import json
import multiprocessing as mp
import os
import pty
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
from functools import lru_cache
from pathlib import Path


@lru_cache(None)
def crc(data):
    value = 0xffffffff
    for word, in struct.iter_unpack('<I', data):
        for bit in range(31, -1, -1):
            top = (value >> 31) ^ ((word >> bit) & 1)
            value = (value << 1) & 0xffffffff
            if top:
                value ^= 0x04c11db7
    return value


def imu():
    sock, _ = listener.accept()
    for i in range(10000):
        frame = struct.pack('<BBIIBB10f', 1, 46, i, i * 5000, 1, 10, *pose, *([0.] * 6))
        try:
            if imu_on:
                sock.send(struct.pack('<Q', time.monotonic_ns()) + b'\xa5\x5a' + frame
                          + struct.pack('<H', binascii.crc_hqx(frame, 0xffff)))
        except OSError:
            return
        time.sleep(.005)


def motors():
    if 3 in os.sched_getaffinity(0):
        os.sched_setaffinity(0, {3})
    cycle = 0
    while True:
        buf = b''
        while len(buf) < 20:
            buf += os.read(master, 20 - len(buf))
        i = buf[2] & 15
        assert i < 14 and buf[2] & 112 == 16
        tx[0] += 1
        if any(buf[4:16]):
            tx[1] += 1
            tx[2] = tx[0]
        if i == 0:
            cycle += 1
        if omit_once.value and i == 0:
            omit_once.value = False
            continue
        if drop.value == i or (sparse.value and i == cycle % 4 and i < 3):
            continue
        rotor = 0
        if follow.value:
            if any(buf[12:16]):
                rotor = struct.unpack_from('<i', buf, 8)[0]
                angles[i] = (8191 + round(rotor / (4 * 288.35))) % 8192
                if i == 2 and hip_bump.value:
                    # Measured right hip during homing: output 44.27°, rotor equivalent 38.68°.
                    angles[i] = round(44.27 * 8192 / 360) - 1
                    rotor = round(38.68 * 32768 * 288.35 / 360)
                    hip_bump.value = False
            else:
                counts = (angles[i] - 8191 + 4096) % 8192 - 4096
                rotor = round(counts * 4 * 288.35)
        rx = struct.pack('<BBBBBBhhiIHH', 252, 238, i | 16, 30, 35, 24, 0, 0, rotor, 0, angles[i], 0)
        os.write(master, rx + struct.pack('<I', crc(rx[2:])))


def cmd(action='status', key=0, owner='a', stale=False):
    global seq
    seq += 1
    msg = f'{action} {owner * 32} {1 if stale else seq} {time.monotonic_ns() // 1000000} {key}'
    client.sendto(('status' if action == 'status' else msg).encode(), str(root / 'command.sock'))
    return json.loads(client.recv(16384))


def wait(condition, timeout=4, pulse=True):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if pulse:
            assert cmd('command')['ok']
        data = cmd()
        if condition(data):
            return data
        time.sleep(.04)
    raise AssertionError({k: v for k, v in data.items() if k != 'joints'})


sys.setswitchinterval(.0001)
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    daemon, model, template = map(Path, sys.argv[1:4])
    shutil.copy(model, root / '63astra_walk.onnx')
    config = root / 'joints.conf'
    config.write_text(template.read_text().replace('right_hip_roll', 'legacy_roll'))
    names = [line.split()[1] for line in template.read_text().splitlines()[1:15]]
    (root / '63astra.conf').write_text('63astra-r4-gh-up-left-v1\n' + ''.join(
        f'{name} 1 1\n' for name in names) + 'axes-imu-verified\nbench-approved 9 14 55 65 1\n')
    master, slave = pty.openpty()
    client = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
    client.bind(str(root / 'client'))
    client.settimeout(2)
    listener = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    observe = '--imu' in sys.argv
    if observe:
        (root / 'imu.sock').symlink_to('/run/microduck/imu/state-1khz.sock')
    else:
        listener.bind(str(root / 'imu.sock'))
        listener.listen()
    seq, drop, imu_on = 0, mp.RawValue("i", -1), True
    omit_once = mp.RawValue("b", False)
    sparse = mp.RawValue("b", False)
    follow = mp.RawValue("b", False)
    hip_bump = mp.RawValue("b", False)
    pose = [.70710678, -.70710678, 0., 0.]
    angles = mp.RawArray("i", [8191] * 14)
    tx = mp.RawArray("i", 3)
    worker = mp.get_context("fork").Process(target=motors, daemon=True)
    worker.start()
    if not observe:
        threading.Thread(target=imu, daemon=True).start()
    proc = subprocess.Popen([daemon.resolve(), '--astra', os.ttyname(slave)], cwd=root,
                            env={**os.environ, 'RUNTIME_DIRECTORY': tmp})
    try:
        for _ in range(100):
            if (root / 'command.sock').exists():
                break
            time.sleep(.025)
        assert cmd()['mode'] == 'idle' and not tx[0]
        assert cmd('connect')['ok']
        if observe:
            wait(lambda r: r['imu'] and r['imuHz'] > 0)
            states = []
            end = time.monotonic() + 60
            while time.monotonic() < end:
                assert cmd("command")["ok"]
                states.append(cmd())
                time.sleep(.03)
            ages = sorted(r["age"] for r in states)
            bad = sum(not r["imu"] for r in states)
            print("samples", len(states), "invalid", bad, "age_p99", ages[int(len(ages)*.99)],
                  "age_max", max(ages), "Hz", states[-1]["imuHz"], "incomplete",
                  sum(r["ack"] != 16383 for r in states))
            assert not tx[1] and not bad
            sys.exit(0)
        wait(lambda r: r['bed'] and r['relaxed'] == 16383)
        assert not cmd('connect', owner='b')['ok'] and not cmd('start')['ok']
        old = config.read_bytes()
        # Tilted by 10° on the bed and 12° standing. Neither tilt becomes a zero offset.
        pose = [.76604444, 0., -.64278761, 0.]
        wait(lambda r: abs(r['raw'][0] - pose[0]) < .001)
        assert cmd('imu-bed')['ok'] and not cmd('imu-stand')['ok']
        assert not (root / 'imu-axes.conf').exists()
        pose = [.99452190, .10452846, 0., 0.]
        wait(lambda r: abs(r['raw'][0] - pose[0]) < .001)
        assert cmd('imu-stand')['ok']
        calibrated = wait(lambda r: r['imuCalibrated'] and r['imu'])
        assert calibrated['imuAxes'] == [1, 3] and abs(calibrated['tilt'] - 12) < .01
        assert (root / 'imu-axes.conf').read_text().split() == ['1', '3']
        pose = [.70710678, -.70710678, 0., 0.]
        wait(lambda r: abs(r['raw'][0] - pose[0]) < .001)
        assert cmd('imu-bed')['ok']
        pose = [.5, -.5, .5, .5]
        wait(lambda r: abs(r['raw'][0] - pose[0]) < .001)
        assert cmd('imu-stand')['ok']
        wait(lambda r: r['imuAxes'] == [-2, -1] and r['tilt'] < 1)
        assert old == config.read_bytes() and not tx[1]
        pose = [.70710678, -.70710678, 0., 0.]
        wait(lambda r: r['bed'] and r['relaxed'] == 16383)
        assert cmd('calibrate')['ok']
        wait(lambda r: r['count'] > 3)
        angles[3] = 500
        assert wait(lambda r: r['mode'] == 'fault')['axis'] == 3
        assert old == config.read_bytes()
        angles[3] = 8191
        wait(lambda r: r['relaxed'] == 16383)
        assert cmd('reset')['ok']
        wait(lambda r: r['mode'] == 'observe' and r['relaxed'] == 16383)
        for failure in ('连续丢帧', '标定超时'):
            assert cmd('calibrate')['ok']
            wait(lambda r: r['count'] > 3)
            if failure == '连续丢帧':
                drop.value = 0
            else:
                sparse.value = True
            fault = wait(lambda r: r['mode'] == 'fault', timeout=6)
            assert failure in fault['reason'], fault['reason']
            assert old == config.read_bytes()
            drop.value = -1
            sparse.value = False
            wait(lambda r: r['relaxed'] == 16383)
            assert cmd('reset')['ok']
            wait(lambda r: r['mode'] == 'observe' and r['relaxed'] == 16383)
        assert cmd('calibrate')['ok']
        wait(lambda r: r['count'] > 3)
        omit_once.value = True
        assert wait(lambda r: r['calibrated'])['count'] == 100 and not omit_once.value
        assert next(root.glob('*.bak')).read_bytes() == old
        pose = [.5, -.5, .5, .5]
        wait(lambda r: r['tilt'] < 1)
        assert cmd('shadow')['ok']
        wait(lambda r: r['mode'] == 'shadow' and r['inference'] > 0)
        assert not tx[1]
        assert not cmd('command', stale=True)['ok']
        assert cmd('command', 2)['ok']
        wait(lambda r: r['key'] == 2, pulse=False)
        wait(lambda r: not r['key'], pulse=False)
        wait(lambda r: r['mode'] == 'fault', timeout=5, pulse=False)
        assert cmd('connect')['ok']
        wait(lambda r: r['relaxed'] == 16383)
        assert cmd('reset')['ok']
        time.sleep(.36)
        # Start from slumped/arbitrary limp angles and tilted body (45°); must home cleanly without range rejection.
        folded = [26.02, 9.38, -61.85, 41.04, 2.81, -4.86, -5.53, 61.72, 27.34, 1.72, -45.6, -44.01, -5.92, 5.54]
        angles[:] = [(8191 + round(q * 8192 / 360)) % 8192 for q in folded]
        follow.value = True
        pose = [.653281, -.653281, .270598, .270598]
        wait(lambda r: 44 < r['tilt'] < 46 and r['joints'][2][0] < -60 and r['joints'][7][0] > 60 and r['relaxed'] == 16383)
        hip_bump.value = True
        assert cmd('start')['ok']
        wait(lambda r: r['mode'] == 'prepare' and not hip_bump.value)
        wait(lambda r: r['mode'] == 'prepare' and abs(r['joints'][2][1]) < .1 and abs(r['joints'][7][1]) < .1, timeout=5)
        time.sleep(.25)
        assert cmd()['mode'] == 'prepare'
        pose = [.5, -.5, .5, .5]
        wait(lambda r: r['mode'] == 'balance')
        assert tx[1]
        drop.value = 4
        assert wait(lambda r: r['mode'] == 'fault')['axis'] == 4
        drop.value = -1
        wait(lambda r: r['relaxed'] == 16383)
        assert cmd('reset')['ok']
        time.sleep(.36)
        assert cmd('start')['ok']
        imu_on = False
        assert 'IMU' in wait(lambda r: r['mode'] == 'fault')['reason']
        assert cmd('stop')['ok']
        time.sleep(.1)
        assert tx[0] - tx[2] >= 28
        print('PASS idle calibration rollback owner sequence shadow heartbeat prepare balance drop IMU stop')
    finally:
        proc.terminate()
        proc.wait(5)
        worker.terminate()
        worker.join()
