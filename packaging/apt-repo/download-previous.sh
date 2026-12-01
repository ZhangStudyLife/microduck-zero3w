#!/bin/bash
# Get the previous release through APT so its signed index and package hashes are checked.
set -eu
out=$(realpath -m "$1")
mkdir -p "$out"
upstream=$(dpkg-parsechangelog --offset 1 --count 1 -SVersion)
tag=v$upstream
locked_version() {
    git show "$tag:$1" | python3 -c 'import json,sys; print(json.load(sys.stdin)["version"])'
}
runtime=$(locked_version packaging/speech-runtime/runtime.lock)
models=$(locked_version packaging/voice-models/manifest.json)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
url=https://zhangstudylife.github.io/microduck-zero3w
key=$(realpath "$(dirname "$0")/microduck.gpg")
mkdir -p "$tmp/lists/partial"
echo "deb [arch=arm64 signed-by=$key] $url/ ./" > "$tmp/source.list"
opts=(-o "Dir::Etc::sourcelist=$tmp/source.list" -o Dir::Etc::sourceparts=-
    -o "Dir::State::lists=$tmp/lists" -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache=
    -o APT::Architecture=arm64 -o "APT::Sandbox::User=$(id -un)")
apt-get "${opts[@]}" update --error-on=any
version=$(apt-cache "${opts[@]}" madison microduck-zero3w-full |
    awk -v v="$upstream" '$3 == v || index($3, v "+build") == 1 {print $3; exit}')
test -n "$version"
mapfile -t names < <(git show "$tag:debian/control" | awk '/^Package:/{print $2}')
packages=("microduck-speech-runtime=$runtime" "microduck-speech-runtime-dev=$runtime" "microduck-voice-models=$models")
for name in "${names[@]}"; do packages+=("$name=$version"); done
(cd "$out" && apt-get "${opts[@]}" download "${packages[@]}")
