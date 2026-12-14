"""首次装配检查。只读状态，生成待复核的方向文件，不接管总线或批准带力。"""
import json
import math
import statistics
import sys
import time
import urllib.request
from pathlib import Path

base = Path(__file__).resolve().parents[2] / "daemons"
names = json.loads((base / "control/63astra.json").read_text())["joints"]
axes = json.loads((base / "view/static/astra.json").read_text())
http = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def state():
    with http.open("http://10.29.0.9:8080/api/control/status", timeout=1) as response:
        row = json.load(response)
    if row["mode"] != "observe" or row["relaxed"] != 16383 or not row["imu"] or not row["calibrated"]:
        raise RuntimeError("请先完成标定，在另一台设备上保持零力矩观察，确认 IMU 与 14 轴反馈正常")
    return row


def wrap(angle):
    return (angle + 180) % 360 - 180


def repeat(files):
    if len(files) != 10:
        raise ValueError("请传入独立取放后的十份 joints.conf")
    rows = []
    for path in files:
        data = [s.split() for s in Path(path).read_text().splitlines() if s and not s.startswith("#")]
        if [r[1] for r in data[:14]] != names or any(r[2] != "1" for r in data[:14]):
            raise ValueError(path)
        rows.append([float(r[3]) for r in data[:14]])
    for i, name in enumerate(names):
        values = [wrap(row[i] - rows[0][i]) for row in rows]
        spread = max(values) - min(values)
        print(name, "均值 %.3f° 标准差 %.3f° 极差 %.3f°" % (
            (rows[0][i] + statistics.mean(values)) % 360, statistics.pstdev(values), spread),
            "通过" if spread <= (1 if i < 10 else 2) else "超差")


def verify_imu():
    input("扶正、保持静止后按回车")
    if state()["tilt"] > 5:
        raise RuntimeError("直立方向不符")
    for i, action in enumerate(("左侧抬高", "前倾", "左转")):
        input(f"从直立开始，回车后在 3 秒内缓慢{action}约 20°，停住")
        origin = state()
        a, b, c, d = origin["body"]
        values = []
        end = time.monotonic() + 3
        last = origin
        while time.monotonic() < end:
            time.sleep(.03)
            current = state()
            r, x, y, z = current["body"]
            vector = (a*x-b*r-c*z+d*y, a*y+b*z-c*r-d*x, a*z-b*y+c*x-d*r)
            sign = 1 if a*r+b*x+c*y+d*z > 0 else -1
            angle = math.degrees(2*math.asin(max(-1, min(1, sign*vector[i]))))
            values.append(math.degrees(current["gyro"][i])*(current["ms"]-last["ms"])/1000)
            last = current
        print(action, "四元数 %.1f° 角速度积分 %.1f°" % (angle, sum(values)))
        if not 10 < angle < 40 or abs(angle-sum(values)) > 6:
            raise RuntimeError("方向或幅度不一致，请核对安装、采样与操作")


def measure():
    input("将机身放回 R4，保持静止后按回车")
    if not state()["bed"]:
        raise RuntimeError("仰卧姿态不符")
    verify_imu()
    signs = ["63astra-r4-gh-up-left-v1"]
    for i, name in enumerate(names):
        axis = [round(x, 3) for x in axes[i][1:]]
        input(f"ID {i} {name}，托稳其余关节，靠近零位后按回车")
        before = state()["joints"]
        input(f"沿父刚体坐标轴 {axis} 右手正向小幅转动，保持后按回车")
        after = state()["joints"]
        output = [wrap(a[2]-b[2]) for a, b in zip(after, before, strict=True)]
        rotor = math.degrees(after[i][3]-before[i][3])/288.35
        if max(range(14), key=lambda j: abs(output[j])) != i or min(abs(output[i]), abs(rotor)) < 3:
            raise RuntimeError(f"ID 或运动幅度不符，编码器变化 {output}，转子折算 {rotor}")
        if abs(abs(rotor)-abs(output[i])) > 6:
            raise RuntimeError("输出轴和转子角度变化不符")
        signs.append(f"{name} {1 if output[i] > 0 else -1} {1 if rotor > 0 else -1}")
        print(signs[-1])
    Path("63astra.draft").write_text("\n".join(signs) + "\n", encoding="ascii")
    print("已写入 63astra.draft，尚未签认方向或开放带力。")


if __name__ == "__main__":
    if len(sys.argv) > 1:
        repeat(sys.argv[1:])
    else:
        measure()
