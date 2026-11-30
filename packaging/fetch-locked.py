"""Populate a package input directory from its pinned release assets."""
import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def verify(path, expected):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    if digest.hexdigest() != expected:
        sys.exit(f"{path.name}: expected SHA-256 {expected}, got {digest.hexdigest()}")


def download(url, target):
    subprocess.run(["curl", "-fsSL", "-o", str(target), url], check=True)


lock_path, destination = map(Path, sys.argv[1:])
lock = json.loads(lock_path.read_text(encoding="utf-8"))
for archive in lock["archives"]:
    with tempfile.TemporaryDirectory() as tmp:
        bundle = Path(tmp) / archive["url"].rsplit("/", 1)[1]
        download(archive["url"], bundle)
        verify(bundle, archive["sha256"])
        shutil.unpack_archive(bundle, tmp)
        for name, digest in archive["files"].items():
            target = destination / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(Path(tmp) / archive["directory"] / target.name, target)
            verify(target, digest)

for name, source in lock["files"].items():
    target = destination / name
    target.parent.mkdir(parents=True, exist_ok=True)
    if "url" in source:
        download(source["url"], target)
    else:
        shutil.copyfile(lock_path.parent / source["path"], target)
    verify(target, source["sha256"])

print(lock["version"])
