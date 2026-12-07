"""Regenerate the five C++ parity fixtures with rl_train/eval_cpu.py."""
import json
from pathlib import Path
import sys

import mujoco as mj
import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(Path(sys.argv[1]).resolve()))
from eval_cpu import FULL, Policy, body_vector, sha

model = mj.MjModel.from_xml_path(str(FULL))
data = mj.MjData(model)
manifest = json.loads((HERE / "policy/policy_manifest.json").read_text())
onnx = HERE / "policy/best_policy.onnx"
assert sha(onnx) == manifest["sha256"] and sha(FULL) == manifest["model_sha256"]
reference = Policy(onnx, manifest, model)
# The fixture's right ankle has a narrower physical calibration than the CAD joint.
reference.limits[0] = np.maximum(reference.limits[0, 0], -.03), np.minimum(reference.limits[0, 1], .04)
torso_to_body = body_vector(np.eye(3), np.stack).T
direction = np.where(np.arange(10) % 2, -1, 1)
cases = [
    ((1, 0, 0, 0), (0, 0, 0)),
    ((.99, 0, .13, 0), (.15, .02, 0)),
    ((.98, .12, -.05, .20), (0, -.08, .60)),
    ((.94, -.14, .11, -.30), (0, 0, 0)),
    ((.97, .07, -.19, .13), (-.10, 0, -.60)),
]
vectors = []
for i, (quat, cmd) in enumerate(cases):
    quat = np.asarray(quat) / np.linalg.norm(quat)
    body_rot = np.empty(9)
    mj.mju_quat2Mat(body_rot, quat)
    mj.mj_resetDataKeyframe(model, data, model.key("stand").id)
    mj.mju_mat2Quat(data.qpos[3:7], (body_rot.reshape(3, 3) @ torso_to_body).ravel())
    gyro = np.array([1., -2., .5]) * i
    q = np.sin(np.arange(10) + i) * .15
    dq = np.cos(np.arange(10) - i) * 1.3
    data.qvel[3:6] = torso_to_body.T @ gyro
    data.qpos[reference.qa], data.qvel[reference.va] = q, dq
    mj.mj_forward(model, data)
    reference.decide(data, cmd)
    vectors.append(dict(quat=quat.tolist(), gyro_dps=np.rad2deg(gyro).tolist(), cmd=cmd,
                        encoder_deg=(174 + direction*np.rad2deg(q)).tolist(),
                        rotor_speed=(direction*dq*(70070/243)).tolist(),
                        gravity=body_vector(-data.xmat[1].reshape(3, 3)[2], np.stack).tolist(),
                        obs=reference.history.ravel().tolist(), action=reference.action.tolist(),
                        goal=reference.goal.tolist()))
(HERE / "test_policy_vectors.json").write_text(json.dumps(vectors, separators=(",", ":")) + "\n")
