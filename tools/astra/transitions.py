"""Replay key releases and reversals on the instrumented, mouthless release model."""
import json
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

source = Path("simulate.py").read_text()
line = next(s for s in source.splitlines() if s.startswith("        c=cmd if"))
source = source.replace(line, "        c=schedule[t]")
namespace = {"__name__": "transitions"}
exec(compile(source, "simulate.py", "exec"), namespace)


def simulate(pair):
    case, pattern = pair
    schedule = [0] * 100
    for cmd, frames in pattern:
        schedule.extend([cmd] * frames)
    schedule.extend([0] * 150)
    namespace["schedule"] = schedule
    result = namespace["run"](("walk.onnx", 7, "full", case, len(schedule), None))
    result["pattern"] = pattern
    return result


if __name__ == "__main__":
    patterns = [
        [(k, 4), (0, 25), (k, 6), (0, 25), (k, 20), (0, 30)] for k in range(1, 7)
    ] + [[(k, 30), (k + 1, 30), (k, 30), (k + 1, 30)] for k in (1, 3, 5)]
    with ProcessPoolExecutor(10) as pool:
        for row in pool.map(simulate, [(i, p) for i in range(5) for p in patterns]):
            print(json.dumps(row), flush=True)
