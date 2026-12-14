"""Run inside a private copy of the 63astra_RL release. Never opens hardware."""
import json
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

from report import score
from simulate import cases, run


def check(item):
    name, sample = item
    index = sample["case"]
    if name == "stress":
        index += len(cases) - 2
    result = run(("walk.onnx", sample["cmd"], "full", index, round(sample["sec"] * 50), None))
    result["suite"] = name
    result["passed"] = bool(score(result)[1])
    return result


if __name__ == "__main__":
    cases.extend([(11, 25, 3.5, .65, 1, 0), (11, 25, 3.5, .65, 1.25, 1)])
    tasks = [(name, json.loads(line)) for name in ("grid", "random", "stress")
             for line in Path(f"tests/{name}.jsonl").read_text().splitlines()]
    with ProcessPoolExecutor(12) as pool:
        for row in pool.map(check, tasks):
            print(json.dumps(row), flush=True)
