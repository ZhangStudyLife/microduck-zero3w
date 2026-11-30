#!/bin/sh
set -eu
umask 022

here=$(dirname "$(realpath "$0")")
out=$(realpath -m "${1:?usage: build-deb.sh OUTPUT_DIR}")
mkdir -p "$out"
pkg=$(mktemp -d)
trap 'rm -rf "$pkg"' EXIT
mkdir "$pkg/DEBIAN"
version=$(python3 "$here/../fetch-locked.py" "$here/manifest.json" "$pkg/usr/share/microduck/models")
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
