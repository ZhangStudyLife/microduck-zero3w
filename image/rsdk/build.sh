#!/bin/sh
set -eu

recipe=$(realpath "$(dirname "$0")/microduck-cli.jsonnet")
sdk=$(realpath "${1:?usage: build.sh RSDK_CHECKOUT DEBS_DIR OUTPUT_DIR}")
debs=$(realpath "${2:?missing local debs directory}")
out=$(realpath -m "${3:?missing output directory}")
mkdir -p "$out"
work=$(mktemp -d "$out/.rsdk.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"
cp -a "$sdk/src" .
ln -s "$sdk/externals" externals
cp "$recipe" src/share/rsdk/build/
printf '\n+ (import "microduck-cli.jsonnet")\n' >> src/share/rsdk/build/rootfs.jsonnet
src/bin/rsdk build --no-cache --debs "$debs" radxa-zero3 bookworm cli
xz -T0 out/radxa-zero3_bookworm_cli/output.img
mv out/radxa-zero3_bookworm_cli/output.img.xz "$out/microduck-zero3w-bookworm-cli.img.xz"
