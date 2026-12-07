#!/usr/bin/env python3
"""用PTY模拟15台电机，不访问真实USB；测试串口驱动、单轴保护、零力矩释放、state.sock流与IPC。"""
from functools import lru_cache
import csv
import json
import math
import os
from pathlib import Path
import pty
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time

# PTY 电机和断言共用解释器。默认 5 ms 的 GIL 切换周期长于 2 ms 的电机应答期限。
sys.setswitchinterval(.00025)


def crc_byte(i):
    value = i << 24
    for _ in range(8):
        value = ((value << 1) ^ (0x04c11db7 if value & 0x80000000 else 0)) & 0xffffffff
    return value


CRC_TABLE = [crc_byte(i) for i in range(256)]


@lru_cache(maxsize=256)
def crc(data):
    value = 0xffffffff
    for word, in struct.iter_unpack('<I', data):
        value ^= word
        for _ in range(4):
            value = ((value << 8) & 0xffffffff) ^ CRC_TABLE[value >> 24]
    return value


NAMES = [
    'right_ankle', 'right_knee', 'right_hip_pitch', 'right_hip_roll', 'right_hip_yaw',
    'left_ankle', 'left_knee', 'left_hip_pitch', 'left_hip_roll', 'left_hip_yaw',
    'motor_10', 'motor_11', 'motor_12', 'motor_13', 'motor_14',
]

with tempfile.TemporaryDirectory(prefix='s288-bus-') as directory:
    root = Path(directory)
    daemon, cli = sys.argv[1:]
    runtime = root / 'control'
    runtime.mkdir()
    env = {**os.environ, "RUNTIME_DIRECTORY": str(runtime)}
    (root / 'policy').symlink_to(Path(__file__).resolve().parent / 'policy')
    models = root / 'policies'
    models.mkdir()
    (models / 'custom').symlink_to(root / 'policy')
    (root / 'joints.conf').write_text('\n'.join(
        f'{i} {NAMES[i]} {int(i in (0, 5))} 0 1 -40 60 0.5 .04'
        for i in range(15)) + '\n')
    endpoint = runtime / 'control.sock'
    state_endpoint = runtime / 'state.sock'
    device = root / 'serial'
    state = dict(angle=10.0, rotor=100.0, drop=0, timeout=0, error=0, temperature=30, winding=35, voltage=12.0)
    frames = []
    shutdown = threading.Event()

    def new_serial():
        master, slave = pty.openpty()
        device.unlink(missing_ok=True)
        device.symlink_to(os.ttyname(slave))
        os.close(slave)

        def emulate():
            buffer = b''
            while not shutdown.is_set():
                try:
                    if not select.select([master], [], [], .05)[0]:
                        continue
                    buffer += os.read(master, 4096)
                except OSError:
                    if not device.exists():
                        return
                    time.sleep(.005)
                    continue
                while len(buffer) >= 20:
                    tx, buffer = buffer[:20], buffer[20:]
                    assert tx[:2] == b'\xfe\xee' and crc(tx[:16]) == int.from_bytes(tx[16:], 'little')
                    motor = tx[2] & 15
                    mode = (tx[2] >> 4) & 7
                    kp_wire = struct.unpack_from('<h', tx, 12)[0]
                    frames.append((motor, tx[2], mode, kp_wire, tx[4:16] == bytes(12),
                                   struct.unpack_from('<h', tx, 14)[0]))
                    if motor == 0 and state['drop']:
                        if state['drop'] > 0:
                            state['drop'] -= 1
                        continue
                    if not tx[2] & 128:
                        assert motor == 0 and mode == 0 and state['timeout']
                        state['timeout'] = 0
                    rx = bytearray(22)
                    rx[:2] = b'\xfc\xee'
                    rx[2] = motor | (mode << 4) | (state['timeout'] << 7 if motor == 0 else 0)
                    rx[3:6] = bytes([state['temperature'] if motor == 0 else 30, state['winding'], int(round(state['voltage'] * 2))])
                    struct.pack_into('<iIHH', rx, 10, int(state['rotor'] * 32768 / (2 * math.pi)),
                                     state['error'] if motor == 0 else 0, int(state['angle'] % 360 * 8192 / 360), 0)
                    try:
                        reply = rx + struct.pack('<I', crc(bytes(rx[2:])))
                        if state.get('stall_round') and motor != (frames[-2][0]+1) % 10:
                            # 暂停当前 PTY 测试进程一拍，回包先写好。与电机连续掉线分开测试。
                            os.kill(process.pid, signal.SIGSTOP)
                            try:
                                os.write(master, reply)
                                time.sleep(.024)
                            finally:
                                os.kill(process.pid, signal.SIGCONT)
                                state['stall_round'] = False
                        else:
                            os.write(master, reply)
                    except OSError:
                        return
        worker = threading.Thread(target=emulate, daemon=True)
        worker.start()
        return master, worker

    def query(command):
        with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
            client.settimeout(2)
            client.connect(str(endpoint))
            client.send(command.encode())
            return client.recv(131072).decode()

    def status():
        return dict(item.split('=', 1) for item in query('status').splitlines()[1].split())

    def axis(i):
        return json.loads(query('status-json'))['joints'][i]

    def until(predicate):
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            if predicate():
                return
            time.sleep(.01)
        raise AssertionError('condition timed out: ' + query('status'))

    def ok(command):
        reply = query(command)
        assert reply.startswith('OK'), reply

    master, worker = new_serial()
    log = open(root / 'daemon.log', 'w+')
    process = subprocess.Popen([daemon, str(device)], env=env, cwd=root, stdout=log, stderr=log)
    try:
        until(lambda: endpoint.exists() and state_endpoint.exists())
        until(lambda: status()['online'] == '1')
        assert status()['enabled'] == '0'
        # 启动默认发 mode=1 零力矩（kp_wire == 0）
        until(lambda: any(f[0] == 0 and f[2] == 1 and f[4] for f in frames))

        assert query('policy select custom') == 'OK custom'
        assert (models / 'active_model.txt').read_text() == 'custom\n'
        assert json.loads(query('status-json'))['policy']['model'] == 'custom'

        # 验证 state.sock 实时推送 JSON 状态流
        with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as sub:
            sub.settimeout(2)
            sub.connect(str(state_endpoint))
            pkt = json.loads(sub.recv(16384).decode())
            assert pkt['online'] is True and not any(j['en'] for j in pkt['joints'])
            assert len(pkt['joints']) == 10 and pkt['joints'][3]['name'] == 'right_hip_roll'
            sub.recv(16384)
            start = time.monotonic()
            for _ in range(10):
                sub.recv(16384)
            assert .30 < time.monotonic() - start < .55

        # 未标定的电机 1 拒绝 arm
        assert query('joint arm 1').startswith('ERR')

        # 标定好的电机 0 正常 arm 并斜坡移动
        until(lambda: axis(0)['on'])
        ok('joint arm 0')
        until(lambda: status()['enabled'] == '1' and any(f[0] == 0 and f[2] == 1 and f[3] > 0 for f in frames))
        ok('joint move 0 15')
        assert float(status()['target_deg']) == 15.0
        for value, target in [('61', 60.0), ('-41', -40.0)]:
            ok('joint move 0 ' + value)
            assert float(status()['target_deg']) == target
        result = subprocess.run([sys.executable, cli, 'joint', 'move', '0', 'nan'], env=env, capture_output=True, text=True)
        assert result.returncode == 1 and result.stdout.startswith('ERR')
        until(lambda: axis(5)['on'])
        ok('joint arm 5')
        state['temperature'] = 95
        until(lambda: axis(0)['last_reason'] == 'case_temp' and not axis(0)['en'])
        assert axis(5)['en'] and query('joint arm 0').startswith('ERR')
        state['temperature'] = 30
        until(lambda: axis(0)['ct'] == 30)
        ok('joint arm 0')
        state['error'] = 512
        until(lambda: axis(0)['last_reason'] == 'motor_error_512' and not axis(0)['en'])
        state['error'] = 0
        until(lambda: not axis(0)['err'])
        ok('joint arm 0')
        before_fail = int(status()['failures'])
        state['drop'] = 1
        until(lambda: int(status()['failures']) > before_fail)
        assert axis(0)['on'] and axis(0)['en']
        state['drop'] = -1
        until(lambda: axis(0)['last_reason'] == 'offline' and not axis(0)['en'])
        assert axis(5)['en']
        state['drop'] = 0
        until(lambda: axis(0)['on'])
        ok('joint arm 0')
        state['timeout'] = 1
        until(lambda: any(f[0] == 0 and f[2] == 0 for f in frames))
        until(lambda: not axis(0)['to'] and not axis(0)['en'])
        ok('clear-timeout 0')
        ok('home-all')
        ok('relax-all')
        assert not axis(5)['en']
        assert sum(f[2] == 0 for f in frames) == 1
        assert all(bool(f[1] & 128) == (f[2] != 0) for f in frames)

        device.unlink()
        os.close(master)
        worker.join(timeout=1)
        until(lambda: 'bus_fault=1' in query('status'))
        master, worker = new_serial()
        until(lambda: status()['online'] == '1')
        assert status()['enabled'] == '0'

        # 正常退出与重启验证
        ok('joint arm 0')
        process.send_signal(signal.SIGTERM)
        assert process.wait(timeout=5) == 0
        assert [f[0] for f in frames[-15:]] == list(range(15))
        assert all(f[2] == 1 and f[4] for f in frames[-15:])
        process = subprocess.Popen([daemon, str(device)], env=env, cwd=root, stdout=log, stderr=log)
        until(lambda: endpoint.exists() and status()['online'] == '1')
        assert status()['enabled'] == '0'
        assert json.loads(query('status-json'))['policy']['model'] == 'custom'
        print('PASS: PTY/CRC/IPC/state.sock, mode1 zero-torque relax, per-axis stop/re-arm, timeout pulse, USB reopen')
        process.terminate()
        assert process.wait(timeout=5) == 0
        # 仅更新临时 PTY 的标定，两个输入套接字也位于同一临时目录。
        (root / 'joints.conf').write_text(''.join(
            f'{i} {name} {int(i < 10)} 0 1 -40 60 .5 .04\n' for i, name in enumerate(NAMES)))
        imu = dict(valid=1, quaternion=[1.0, 0.0, 0.0, 0.0], filtered=[0.0] * 6)
        pad = dict(online=0, lx=0, ly=0, rx=0, buttons=0)
        suspend_imu = threading.Event()
        def imu_packet():
            mask = (2 if 'quaternion' in imu else 0) | (8 if 'filtered' in imu else 0)
            payload = struct.pack('<IBB', 0, imu['valid'], mask)
            if mask & 2:
                payload += struct.pack('<4f', *imu['quaternion'])
            if mask & 8:
                payload += struct.pack('<6f', *imu['filtered'])
            wire = bytes([0xa5, 0x5a, 0x01, len(payload), 0, 0, 0, 0]) + payload + b'\x00\x00'
            return struct.pack('<Q', time.monotonic_ns()) + wire
        def sensor(kind, sock_name, packet):
            server = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            (root / kind).mkdir()
            server.bind(str(root / kind / sock_name))
            server.listen(1)
            def serve():
                with server, server.accept()[0] as peer:
                    while not shutdown.wait(.005):
                        if kind == 'imu' and suspend_imu.is_set():
                            continue
                        try:
                            data = packet()
                            peer.send(data if isinstance(data, bytes) else data.encode())
                        except BrokenPipeError:
                            return
            threading.Thread(target=serve, daemon=True).start()
        sensor('imu', 'state-1khz.sock', imu_packet)
        sensor('gamepad', 'state.sock', lambda: 'state=test ' + ' '.join(f'{k}={v}' for k,v in pad.items()))
        process = subprocess.Popen([daemon, str(device)], env=env, cwd=root, stdout=log, stderr=log)

        def policy():
            return json.loads(query('status-json'))['policy']
        def disarmed():
            return not any(j['en'] for j in json.loads(query('status-json'))['joints'])
        until(lambda: endpoint.exists() and policy()['imu_ok'] and axis(9)['on'])
        imu.pop('filtered')
        until(lambda: not policy()['imu_ok'])
        assert query('policy start') == 'ERR imu' and disarmed()
        imu['filtered'] = [0]*6
        imu['quaternion'] = [math.cos(math.radians(25)),0,math.sin(math.radians(25)),0]
        until(lambda: policy()['imu_ok'] and query('policy start') == 'ERR tilt')
        imu['quaternion'] = [1,0,0,0]
        until(lambda: query('policy dry-run') == 'OK')
        dry_frames = len(frames)
        assert query('joint arm 0') == 'ERR policy_active'
        until(lambda: policy()['ms'] > 0)
        state['stall_round'] = True
        until(lambda: not state['stall_round'])
        time.sleep(.12)
        rows = list(csv.DictReader(query('policy trace').splitlines()[1:]))
        assert any(float(r['cycle_ms']) >= 20 and r['tx_mask'] == '1023' for r in rows)
        ok('policy cmd 1 -1 1')
        until(lambda: (p := policy())['vx'] == .15 and p['vy'] == -.08 and p['wz'] == .6)
        until(lambda: policy()['vx'] == 0)
        pad.update(online=1, lx=-1, ly=-1, rx=-1)
        until(lambda: (p := policy())['vx'] == .15 and p['vy'] == .08 and p['wz'] == .6)
        pad.update(lx=.09, ly=-.05, rx=.1)
        ok('policy cmd -.07 0 0')
        until(lambda: policy()['vx'] == -.07)
        pad['buttons'] = 2
        until(lambda: policy()['reason'] == 'gamepad_b')
        assert disarmed() and all(f[4] for f in frames[dry_frames:])
        pad.update(online=0, buttons=0)
        until(lambda: not policy()['pad_ok'])
        ok('policy start')
        assert policy()['state'] == 'prep'
        until(lambda: policy()['state'] == 'run' and policy()['ms'] > 0)
        kp = round(2.98828/(70070/243)**2*1280000)
        kd = round(.08443/(70070/243)**2*128000000)
        assert all(any(f[0] == i and f[3] == kp and f[5] == kd for f in frames[dry_frames:]) for i in range(10))
        imu['quaternion'] = [.91, .0, math.sqrt(1-.91**2), .0]
        until(lambda: policy()['reason'] == 'tilt' and disarmed())
        trace = query('policy trace')
        assert trace.startswith('# reason=tilt total=') and 'step,t_ms,ms,' in trace and '\n1,' in trace
        rows = list(csv.DictReader(trace.splitlines()[1:]))
        assert any(r['phase'] == 'prep' for r in rows)
        assert any(r['phase'] == 'run' and r['tx_mask'] == '1023' and r['ack_mask'] == '1023' for r in rows)
        imu['quaternion'] = [1,0,0,0]
        until(lambda: query('policy start') == 'OK')
        suspend_imu.set()
        until(lambda: policy()['reason'] == 'imu' and disarmed())
        suspend_imu.clear()
        until(lambda: policy()['imu_ok'])
        for field, value, normal, reason in [('error',512,0,'motor_error_512'), ('temperature',95,30,'case_temp'),
                ('winding',90,35,'winding_temp'), ('drop',-1,0,'offline')]:
            until(lambda: query('policy start') == 'OK')
            state[field] = value
            until(lambda: policy()['reason'] == reason and disarmed())
            state[field] = normal
        until(lambda: query('policy start') == 'OK')
        ok('relax-all')
        assert policy()['state'] == 'idle' and disarmed()
        until(lambda: query('policy dry-run') == 'OK')
        ok('policy stop')
        assert disarmed()
        print('PASS: ten-axis PTY PREP/RUN, dry zero wire frames, FOC gains, IMU/axis faults, pad B, web expiry')
    finally:
        process.send_signal(signal.SIGTERM)
        assert process.wait(timeout=5) == 0
        shutdown.set()
        os.close(master)
        worker.join(timeout=1)
        log.seek(0)
        print(log.read())
        log.close()
