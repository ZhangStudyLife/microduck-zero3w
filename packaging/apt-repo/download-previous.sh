#!/bin/bash
# Download the latest project release and vendor packages from the signed stable index.
set -euo pipefail
out=$(realpath -m "$1")
mkdir -p "$out"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
url=${APT_URL:-https://zhangstudylife.github.io/microduck-zero3w}
key=$(realpath "$(dirname "$0")/microduck.gpg")
mkdir -p "$tmp/lists/partial"
echo "deb [arch=arm64 signed-by=$key] $url/ ./" > "$tmp/source.list"
opts=(-o "Dir::Etc::sourcelist=$tmp/source.list" -o Dir::Etc::sourceparts=-
    -o "Dir::State::lists=$tmp/lists" -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache=
    -o Dir::State::status=/dev/null -o APT::Architecture=arm64 -o "APT::Sandbox::User=$(id -un)")
apt-get "${opts[@]}" update --error-on=any
cache=(apt-cache "${opts[@]}")
version=$("${cache[@]}" --no-all-versions show microduck-zero3w-full | sed -n 's/^Version: //p')
test -n "$version"
"${cache[@]}" show '?source-package(^microduck$)' |
    awk -v v="$version" '/^Package: / {name=$2} /^Version: / && $2==v {print name "=" v}' > "$tmp/project"
test -s "$tmp/project"
mapfile -t packages < "$tmp/project"
vendor=(microduck-speech-runtime microduck-speech-runtime-dev microduck-voice-models)
if "${cache[@]}" show microduck-asr-default >/dev/null 2>&1; then
    vendor+=(microduck-asr-default)
fi
(cd "$out" && apt-get "${opts[@]}" download "${packages[@]}" "${vendor[@]}")
