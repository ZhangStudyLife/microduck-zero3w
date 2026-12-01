#!/bin/sh
set -eu

cd "${1:?usage: build-repo.sh DEBS_DIR}"
index=$(mktemp -d .apt-repo.XXXXXX)
trap 'rm -rf "$index"' EXIT

for deb in ./*.deb; do
    if [ -f "$deb" ]; then ln "$deb" "$index/"; fi
done
(cd "$index" && apt-ftparchive packages .) > "$index/Packages"
gzip -n -c "$index/Packages" > "$index/Packages.gz"
(cd "$index" && apt-ftparchive -o APT::FTPArchive::Release::Origin=MicroDuck \
    -o APT::FTPArchive::Release::Label=MicroDuck release .) > "$index/Release.new"
mv "$index/Packages" "$index/Packages.gz" .
mv "$index/Release.new" Release
