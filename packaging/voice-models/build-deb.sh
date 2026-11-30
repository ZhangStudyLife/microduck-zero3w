#!/bin/sh
set -eu

src=$(realpath "${1:?usage: build-deb.sh MODEL_ROOT VERSION OUTPUT_DIR}")
version=${2:?missing model set version}
out=$(realpath -m "${3:?missing output directory}")
manifest=$(dirname "$0")/manifest.json
mkdir -p "$out"
pkg=$(mktemp -d)
trap 'rm -rf "$pkg"' EXIT
mkdir "$pkg/DEBIAN"
python3 - "$manifest" "$src" "$pkg/usr/share/microduck/models" <<'PY'
import json
import shutil
import sys
from pathlib import Path

manifest, source, destination = map(Path, sys.argv[1:])
for name in json.loads(manifest.read_text())["files"]:
    target = destination / name
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(source / name, target)
    target.chmod(0o644)
PY
cat > "$pkg/DEBIAN/control" <<EOF
Package: microduck-voice-models
Version: $version
Architecture: all
Maintainer: MicroDuck maintainers <microduck@localhost>
Section: sound
Priority: optional
Description: MicroDuck English, bilingual and TCN wake-word models and Silero VAD
EOF
chmod 0755 "$pkg" "$pkg/DEBIAN"
dpkg-deb --root-owner-group --build "$pkg" "$out"
