#!/bin/bash
# Get the previous release through APT so its signed index and package hashes are checked.
set -eu
out=$(realpath -m "$1")
mkdir -p "$out"
version=$(dpkg-parsechangelog --offset 1 --count 1 -SVersion)
tag=v$version
mapfile -t names < <(git show "$tag:debian/control" | awk '/^Package:/{print $2}')
packages=()
for name in "${names[@]}"; do packages+=("$name=$version"); done
locked_version() {
    git show "$tag:$1" | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])'
}
runtime=$(locked_version packaging/speech-runtime/runtime.lock)
models=$(locked_version packaging/voice-models/manifest.json)
packages+=("microduck-speech-runtime=$runtime" "microduck-speech-runtime-dev=$runtime" "microduck-voice-models=$models")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
url=https://zhangstudylife.github.io/microduck-zero3w
curl -fsSL "$url/microduck.gpg" -o "$tmp/key.gpg"
echo "0f4c7ea210c3f35c6359b5760c36c397a5ff8ace0a353940d2ff0aad978a9463  $tmp/key.gpg" | sha256sum -c -
mkdir -p "$tmp/lists/partial"
echo "deb [arch=arm64 signed-by=$tmp/key.gpg] $url/ ./" > "$tmp/source.list"
apt=(apt-get -o "Dir::Etc::sourcelist=$tmp/source.list" -o Dir::Etc::sourceparts=-
    -o "Dir::State::lists=$tmp/lists" -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache=
    -o APT::Architecture=arm64 -o "APT::Sandbox::User=$(id -un)")
"${apt[@]}" update
(cd "$out" && "${apt[@]}" download "${packages[@]}")
