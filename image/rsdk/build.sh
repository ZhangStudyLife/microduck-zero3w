#!/bin/sh
set -eu

here=$(dirname "$(realpath "$0")")
# shellcheck source=image/rsdk/rsdk.lock
. "$here/rsdk.lock"
debs=$(realpath "${1:?usage: build.sh DEBS_DIR OUTPUT_DIR}")
out=$(realpath -m "${2:?missing output directory}")
mkdir -p "$out"
work=$(mktemp -d "$out/.rsdk.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"
git init -q
git fetch --depth 1 "$repo" "$commit"
git checkout --detach FETCH_HEAD
git submodule update --init --depth 1
cp "$here/microduck-cli.jsonnet" src/share/rsdk/build/
printf '\n+ (import "microduck-cli.jsonnet")\n' >> src/share/rsdk/build/rootfs.jsonnet
src/bin/rsdk build --no-cache --debs "$debs" radxa-zero3 bookworm cli
xz -T0 out/radxa-zero3_bookworm_cli/output.img
mv out/radxa-zero3_bookworm_cli/output.img.xz "$out/microduck-zero3w-bookworm-cli.img.xz"
