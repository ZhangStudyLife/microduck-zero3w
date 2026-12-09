#!/bin/sh
set -eu
umask 022

here=$(dirname "$(realpath "$0")")
out=$(realpath -m "${1:?usage: build-deb.sh OUTPUT_DIR}")
mkdir -p "$out"
pkg=$(mktemp -d)
trap 'rm -rf "$pkg"' EXIT
mkdir "$pkg/DEBIAN"

version=0.1.0
profile=cpu-zipformer-small
manifest="$here/../voice-models/asr-models.json"
dest="$pkg/usr/share/microduck/models/asr/$profile"

python3 - "$manifest" "$profile" "$dest" <<'PY'
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile


def digest(path):
    h = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()


manifest_path, profile, dest_str = sys.argv[1:]
spec = json.loads(Path(manifest_path).read_text(encoding="utf-8"))[profile]
dest = Path(dest_str)
dest.mkdir(parents=True, exist_ok=True)

archive = spec["archive"]
url = "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/" + archive
cache_root = os.environ.get("MICRODUCK_DOWNLOAD_CACHE")
with tempfile.TemporaryDirectory() as tmp:
    if cache_root:
        cache_dir = Path(cache_root) / "asr-default"
        cache_dir.mkdir(parents=True, exist_ok=True)
        tarball = cache_dir / archive
    else:
        tarball = Path(tmp) / archive

    if not tarball.exists():
        part = tarball.with_suffix(tarball.suffix + ".part")
        subprocess.run(
            ["curl", "-fsSL", "--retry", "2", "--retry-all-errors", "--remove-on-error", "-o", str(part), url],
            check=True,
        )
        part.replace(tarball)

    files = spec["files"]
    members = {archive.removesuffix(".tar.bz2") + "/" + src: name for name, (src, _) in files.items()}
    with tarfile.open(tarball, "r|bz2") as bundle:
        for member in bundle:
            if member.name in members and member.isfile():
                name = members.pop(member.name)
                target = dest / name
                with bundle.extractfile(member) as source, target.open("wb") as out_f:
                    shutil.copyfileobj(source, out_f)
                actual = digest(target)
                expected = files[name][1]
                if actual != expected:
                    sys.exit(f"{name}: expected SHA-256 {expected}, got {actual}")
                target.chmod(0o644)
    if members:
        sys.exit("Missing archive members: " + ", ".join(sorted(members)))
PY

cat > "$pkg/DEBIAN/control" <<EOF
Package: microduck-asr-default
Version: $version
Architecture: all
Maintainer: MicroDuck maintainers <microduck@localhost>
Section: sound
Priority: optional
Description: MicroDuck default lightweight bilingual streaming ASR model (cpu-zipformer-small)
EOF
chmod 0755 "$pkg" "$pkg/DEBIAN"
dpkg-deb --root-owner-group --build "$pkg" "$out"
