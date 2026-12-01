"""Populate a package input directory from its pinned release assets."""
import hashlib
import json
import os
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


def download(source, directory):
    # Cache the original asset. Every use still checks the digest from the lock.
    directory = directory / source["sha256"]
    directory.mkdir(parents=True, exist_ok=True)
    asset = directory / source["url"].rsplit("/", 1)[1]
    if not asset.exists():
        subprocess.run(["curl", "-fsSL", "--retry", "2", "--retry-all-errors",
                        "--remove-on-error", "-o", str(asset), source["url"]], check=True)
    verify(asset, source["sha256"])
    return asset


lock_path, destination = map(Path, sys.argv[1:])
lock = json.loads(lock_path.read_text(encoding="utf-8"))
with tempfile.TemporaryDirectory() as tmp:
    cache = Path(os.environ.get("MICRODUCK_DOWNLOAD_CACHE", tmp))
    for archive in lock["archives"]:
        bundle = download(archive, cache)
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
            shutil.copyfile(download(source, cache), target)
        else:
            shutil.copyfile(lock_path.parent / source["path"], target)
            verify(target, source["sha256"])

print(lock["version"])
