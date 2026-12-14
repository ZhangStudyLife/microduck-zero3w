"""Export R4 bodies from CAD and update the release model in a private replay copy."""
import csv
import json
import sys
import xml.etree.ElementTree as ET
from functools import lru_cache
from pathlib import Path

import numpy as np
import trimesh
from scipy.spatial.transform import Rotation

cad, replay, out = map(Path, sys.argv[1:])
removed = {f"solid_{i:03d}" for i in (78, 100, 101, 102, 103, 110, 111, 112, 120, 121)}
source = ET.parse(next(cad.glob("*.xml")))
model = ET.parse(replay / "model/cad_full.xml")
# Web materials only. The original physical model and R4 mass calculation stay unchanged.
finishes = {
    "ivory": ("f6f4ec", .12, .38),
    "support": ("637687", .55, .42),
    "teal": ("f6a72b", .20, .34),
    "graphite": ("293443", .45, .42),
    "metal": ("cdd8dc", .72, .30),
    "brass": ("da8f35", .60, .32),
    "fastener": ("8995a1", .70, .36),
    "pcb": ("1d5554", .12, .58),
    "battery": ("303b45", .05, .65),
    "visor": ("104958", .48, .22),
    "lens": ("0b1929", .4, .14),
}
with (cad / "零件质量.csv").open(encoding="utf-8-sig") as stream:
    mass = {row["geom"]: float(row["估重_g"]) / 1000 for row in csv.DictReader(stream)}


def vector(element, name):
    return np.fromstring(element.get(name, "0 0 0"), sep=" ")


@lru_cache(None)
def mesh(name):
    return trimesh.load(cad / "meshes" / (name + ".stl"))


def placed(geom):
    obj = mesh(geom.get("mesh")).copy()
    if "quat" in geom.attrib:
        obj.apply_transform(trimesh.transformations.quaternion_matrix(vector(geom, "quat")))
    obj.apply_translation(vector(geom, "pos"))
    return obj


def strip(root):
    head = root.find(".//body[@name='head']")
    head.remove(head.find("body[@name='jaw']"))
    for geom in head.findall("geom"):
        if geom.get("name") in removed:
            head.remove(geom)
    return head


head = strip(source)
# Recompute the retained head about its new centre using per-part CAD mass.
parts = []
for geom in head.findall("geom"):
    if geom.get("name") in mass:
        shape = placed(geom)
        shape.density = mass[geom.get("name")] / shape.volume
        parts.append(shape)
total = sum(p.mass for p in parts)
center = sum(p.center_mass * p.mass for p in parts) / total
tensor = np.zeros((3, 3))
for part in parts:
    d = part.center_mass - center
    tensor += part.moment_inertia + part.mass * (d @ d * np.eye(3) - np.outer(d, d))
diag, axes = np.linalg.eigh(tensor)
axes[:, 2] *= np.linalg.det(axes)
assert min(diag) > 0 and 0.18 < total < 0.2
inertia = strip(model).find("inertial")
for field, values in dict(mass=[total], pos=center, diaginertia=diag,
                          quat=np.roll(Rotation.from_matrix(axes).as_quat(), 1)).items():
    inertia.set(field, " ".join(map(str, values)))
act = model.find("actuator")
act.remove(act.find("*[@joint='mouth']"))
key = model.find("keyframe/key")
key.set("qpos", key.get("qpos").rsplit(" ", 1)[0])
model.write(replay / "model/cad_full.xml")
print("Head kg", total, center, diag)

scene = trimesh.Scene(base_frame="world")
for parent in source.findall(".//worldbody") + source.findall(".//body"):
    for body in parent.findall("body"):
        name = body.get("name")
        joint = body.find("joint")
        transform = np.eye(4)
        if joint is not None:
            transform[:3, 3] = vector(body, "pos")
        assert "quat" not in body.attrib
        scene.graph.update(frame_from=parent.get("name", "world"), frame_to=name, matrix=transform)
        for geom in body.findall("geom"):
            if geom.get("name") not in mass:
                continue
            part = geom.get("name")
            finish = {"solid_113": "visor", "solid_116": "lens"}.get(part, geom.get("material"))
            key = geom.get("mesh") + "_" + finish
            if key not in scene.geometry:
                # Split normals at real edges. Simplifying the CAD shells distorted holes and flat panels.
                obj = trimesh.graph.smooth_shade(mesh(geom.get("mesh")), angle=np.radians(38), facet_minarea=None)
                rgb, metal, roughness = finishes[finish]
                material = trimesh.visual.material.PBRMaterial(
                    name=finish, baseColorFactor=list(bytes.fromhex(rgb)) + [255],
                    metallicFactor=metal, roughnessFactor=roughness)
                obj.visual = trimesh.visual.TextureVisuals(material=material)
                scene.geometry[key] = obj
            matrix = trimesh.transformations.quaternion_matrix(vector(geom, "quat")) if "quat" in geom.attrib else np.eye(4)
            matrix[:3, 3] = vector(geom, "pos")
            scene.graph.update(frame_from=name, frame_to=part, matrix=matrix, geometry=key)
scene.export(out / "astra.glb", include_normals=True)
joints = {b.find("joint").get("name"): [b.get("name"), *vector(b.find("joint"), "axis")]
          for b in source.findall(".//body") if b.find("joint") is not None}
assert len(joints) == 14
(out / "astra.json").write_text(json.dumps([joints[a.get("joint")] for a in act], indent=2))
