#!/usr/bin/env python3
"""从实物 CAD 导出 WebGL 网格。尺寸和位姿用米，关节范围用弧度。"""
import json
from pathlib import Path
import xml.etree.ElementTree as ET

import numpy as np


VIEW = Path(__file__).resolve().parents[1]
CAD = VIEW.parents[2] / "sw_s288_real/MUJOCO_Model/asbuilt_stand/cad_dry.xml"
OMIT = {f"part_{i:02}" for i in (3, 15, 23, 37, 38, 16, 17, 24, 25, 26, 39)}
MIRROR = {"part_27": "part_18", "part_28": "part_19"}
SIMPLIFY = {"part_05", "part_11", "part_29", "part_30"}
FACET = np.dtype([("normal", "<f4", 3), ("vertices", "<f4", (3, 3)), ("attr", "<u2")])


def numbers(element, key, default=None):
    return [float(x) for x in element.get(key, default).split()]


def pack_mesh(asset, meshdir, buffer, indices):
    facets = np.fromfile(meshdir / asset.get("file"), dtype=FACET, offset=84)
    vertices, faces = np.unique(facets["vertices"].reshape(-1, 3), axis=0, return_inverse=True)
    vertices = vertices.astype(float) * numbers(asset, "scale", "1 1 1")
    faces = faces.reshape(-1, 3)
    if asset.get("name") in SIMPLIFY:
        # 仅合并这四件高密零件上同一 0.4 mm 小格内的点，保留原包围盒的六个极面。
        _, groups = np.unique(np.rint(vertices / 0.0004).astype(int), axis=0, return_inverse=True)
        groups = groups.ravel()
        counts = np.bincount(groups)
        merged = np.column_stack([np.bincount(groups, weights=v) / counts for v in vertices.T])
        for axis, coords in enumerate(vertices.T):
            for extreme in (coords.min(), coords.max()):
                merged[groups[coords == extreme], axis] = extreme
        vertices, faces = merged, groups[faces]
        a, b, c = faces.T
        faces = faces[(a != b) & (b != c) & (a != c)]

    triangles = vertices[faces]
    normals = np.zeros_like(vertices)
    face_normal = np.cross(triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0])
    for corner in faces.T:
        np.add.at(normals, corner, face_normal)
    length = np.linalg.norm(normals, axis=1, keepdims=True)
    normals /= np.where(length > 0, length, 1)
    lo, hi = vertices.min(axis=0), vertices.max(axis=0)
    center, extent = (lo + hi) / 2, (hi - lo) / 2
    quantized = np.rint((vertices - center) / np.where(extent > 0, extent, 1) * 32767)
    pos_offset = len(buffer)
    buffer.extend(quantized.astype("<i2").tobytes())
    normal_offset = len(buffer)
    buffer.extend(np.rint(normals * 127).astype("i1").tobytes())
    if len(buffer) % 2:
        buffer.append(0)
    index_offset = len(indices)
    assert len(vertices) <= 65535
    indices.extend(faces.astype("<u2").tobytes())
    return dict(name=asset.get("name"), center=center.tolist(), extent=extent.tolist(),
                positions=pos_offset, normals=normal_offset, indices=index_offset,
                vertices=len(vertices), count=faces.size)


def main():
    xml = ET.parse(CAD)
    meshdir = CAD.parent / xml.find("compiler").get("meshdir")
    buffer, indices, meshes, mesh_id = bytearray(), bytearray(), [], {}
    for asset in xml.findall("asset/mesh"):
        name = asset.get("name")
        if name not in OMIT and name not in MIRROR:
            mesh_id[name] = len(meshes)
            meshes.append(pack_mesh(asset, meshdir, buffer, indices))
    for mesh in meshes:
        mesh["indices"] += len(buffer)
    buffer.extend(indices)
    joint_ids = {m.get("joint"): i for i, m in enumerate(xml.findall("actuator/motor"))}
    bodies = []

    def visit(node, parent):
        index = len(bodies)
        body = dict(name=node.get("name"), parent=parent, pos=numbers(node, "pos", "0 0 0"),
                    quat=numbers(node, "quat", "1 0 0 0"), geoms=[])
        bodies.append(body)
        joint = node.find("joint")
        if joint is not None:
            name = joint.get("name")
            body["joint"] = dict(name=name, id=joint_ids[name], pos=numbers(joint, "pos"),
                                 axis=numbers(joint, "axis"), range=numbers(joint, "range"))
        for geom in node.findall("geom"):
            source = geom.get("mesh")
            if source is None or source in OMIT:
                continue
            body["geoms"].append(dict(name=geom.get("name"), source=source,
                mesh=mesh_id[MIRROR.get(source, source)], mirror=source in MIRROR,
                pos=numbers(geom, "pos", "0 0 0"), quat=numbers(geom, "quat", "1 0 0 0"),
                rgba=numbers(geom, "rgba")))
        for child in node.findall("body"):
            visit(child, index)

    visit(xml.find("worldbody/body"), -1)
    stand = numbers(xml.find("keyframe/key[@name='stand']"), "qpos")
    assert len(buffer) < 1_000_000
    output = VIEW / "static"
    (output / "microduck.bin").write_bytes(buffer)
    (output / "microduck.json").write_text(json.dumps(
        dict(stand=stand, bodies=bodies, meshes=meshes), separators=(",", ":")) + "\n", encoding="utf-8")
    print(f"{len(bodies)} bodies, {len(joint_ids)} joints, {len(meshes)} meshes, {len(buffer):,} bytes")


if __name__ == "__main__":
    main()
