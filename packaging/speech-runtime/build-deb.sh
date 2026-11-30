#!/bin/sh
set -eu

sdk=$(realpath "${1:?usage: build-deb.sh SDK VERSION OUTPUT_DIR}")
version=${2:?missing runtime version}
out=$(realpath -m "${3:?missing output directory}")
mkdir -p "$out"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

arch=$(dpkg --print-architecture)
test "$arch" = arm64
triplet=$(dpkg-architecture -qDEB_HOST_MULTIARCH)
name=microduck-speech-runtime
rt=debian/$name
dev=debian/$name-dev
lib=/usr/lib/$triplet/microduck
inc=/usr/include/microduck-speech-runtime
pc=$dev/usr/lib/$triplet/pkgconfig
mkdir -p "$rt$lib" "$rt/DEBIAN" "$dev$inc" "$dev/DEBIAN" "$pc"
test -f "$sdk/include/c-api.h"
test -f "$sdk/include/onnxruntime_c_api.h"
test -f "$sdk/lib/libsherpa-onnx-c-api.so"
test -f "$sdk/lib/libonnxruntime.so"
cp -a "$sdk/include/." "$dev$inc/"
cp -a "$sdk"/lib/*.so* "$rt$lib/"

cat > debian/control <<EOF
Source: $name
Maintainer: MicroDuck maintainers <microduck@localhost>

Package: $name
Architecture: arm64
Description: Speech inference runtime
EOF
set --
for so in "$rt$lib"/*.so*; do
    if [ -L "$so" ]; then continue; fi
    readelf -h "$so" | grep -q 'Machine:.*AArch64'
    patchelf --set-rpath '$ORIGIN' "$so"
    soname=$(patchelf --print-soname "$so")
    printf '%s %s (= %s)\n' "$soname" "$name" "$version" >> "debian/$name.symbols"
    set -- "$@" "-e$so"
done
dpkg-gensymbols -q -p"$name" -P"$rt" -v"$version" "$@"
deps=$(dpkg-shlibdeps -O -l"$rt$lib" -S"$rt" -x"$name" -xrknpu2-rk356x "$@")
cat > "$rt/DEBIAN/control" <<EOF
Package: $name
Version: $version
Architecture: $arch
Maintainer: MicroDuck maintainers <microduck@localhost>
Section: libs
Priority: optional
Depends: rknpu2-rk356x, ${deps#shlibs:Depends=}
Description: Sherpa-ONNX and ONNX Runtime for MicroDuck speech inference
EOF
cat > "$dev/DEBIAN/control" <<EOF
Package: $name-dev
Version: $version
Architecture: $arch
Maintainer: MicroDuck maintainers <microduck@localhost>
Section: libdevel
Priority: optional
Depends: $name (= $version)
Description: C API headers and pkg-config metadata for MicroDuck speech inference
EOF
cat > "$pc/$name.pc" <<EOF
Name: $name
Description: Sherpa-ONNX and ONNX Runtime C APIs
Version: $version
Cflags: -I$inc
Libs: -L$lib -lsherpa-onnx-c-api -lonnxruntime
EOF
dpkg-deb --root-owner-group --build "$rt" "$out"
dpkg-deb --root-owner-group --build "$dev" "$out"
