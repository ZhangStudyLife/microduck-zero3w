"""Compare the ARM64 astra-test output against the original NumPy network."""
import sys
from pathlib import Path

import numpy as np

root = Path(sys.argv[1])
x = np.random.default_rng(638721).uniform(-1., 1., (512, 205)).astype("f")
x.tofile(root / "input.f32")
if len(sys.argv) == 3:
    weights = np.load(root / "walk.npz")
    x = (x * weights["scale"]).clip(-8, 8)
    for i in (0, 2, 4, 6):
        x = x @ weights[f"net.{i}.weight"].T + weights[f"net.{i}.bias"]
        if i != 6:
            x = np.where(x < 0, np.expm1(x.clip(-40, 0)), x)
    output = np.fromfile(sys.argv[2], dtype="f").reshape(512, 10)
    error = np.abs(np.tanh(x) - output).max()
    print("512x10 max abs error", error)
    assert error <= 1e-5
    from math import cos, pi, sin

    commands = [[0, 0, 0], [.12, 0, 0], [-.08, 0, 0], [0, .065, 0],
                [0, -.065, 0], [0, 0, .6], [0, 0, -.6]]
    trace = np.fromfile(sys.argv[2] + ".policy", dtype="f").reshape(512, 215)
    phase = 0.
    history = None
    speed = np.zeros(10)
    goal = np.zeros(10)
    last = np.zeros(10)
    prior = -1
    maximum = 0.
    for t, row in enumerate(np.fromfile(root / "input.f32", dtype="f").reshape(512, 205)):
        c = (t // 11) % 7
        ref = np.array(commands[c], dtype=float)
        if c != prior:
            yaw = bias = correction = 0.
        prior = c
        if 1 <= c <= 4:
            bias = np.clip(bias + yaw*.02, -.18, .18)
            correction += .18*(np.clip(-1.3*yaw-.32*bias, -.17, .17)-correction)
            ref[2] = correction
        if t:
            for _ in range(20):
                speed += (row[16:26]-speed)*(1-np.exp(-1/14))
        frame = np.r_[ref, row[:16], speed, last, sin(phase), cos(phase)]
        history = np.tile(frame, 5) if history is None else np.r_[history[41:], frame]
        last = output[t]
        desired = np.clip(.35*last, np.radians([-40,-50,-45,-17,-24,-50,-85,-63,-27,-18]),
                          np.radians([50,85,63,27,18,40,50,45,17,24]))
        goal += .5*(desired-goal)
        phase = (phase+2*pi*1.8*.02) % (2*pi) if c else 0.
        if 1 <= c <= 4:
            g = -row[:3].astype(float)
            yaw += .02*(g[1]*row[4]+g[2]*row[5])/max(.5, 1-g[0]**2)
        maximum = max(maximum, np.max(np.abs(trace[t]-np.r_[history, goal])))
    print("512 frames history and targets max abs error", maximum)
    assert maximum <= 1e-5
