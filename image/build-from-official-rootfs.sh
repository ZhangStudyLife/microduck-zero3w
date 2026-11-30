#!/bin/sh
set -eu

lock=$(realpath "$(dirname "$0")/base.lock")
debs=$(realpath "${1:?usage: build-from-official-rootfs.sh DEBS_DIR OUTPUT_DIR}")
out=$(realpath -m "${2:?missing output directory}")
test "$(id -u)" = 0
mkdir -p "$out"
work=$(mktemp -d "$out/.rootfs.XXXXXX")
trap 'rm -rf "$work"' EXIT
cd "$work"
base=radxa-zero3_bookworm_kde_b1
while read -r digest url; do
    case "$url" in
        *.rootfs.tar.xz|*.build-512-image)
            file=${url##*/}
            curl -fL "$url" -o "$file"
            printf '%s  %s\n' "$digest" "$file" | sha512sum -c - ;;
    esac
done < "$lock"

mkdir root repo
tar --numeric-owner --xattrs --xattrs-include='*' --acls -xJpf "$base.rootfs.tar.xz" -C root
cp "$debs"/*.deb repo/
(cd repo && dpkg-scanpackages . /dev/null > Packages)
chmod 0755 repo
printf 'deb [trusted=yes] file:/mnt/microduck-debs ./\n' > root/etc/apt/sources.list.d/microduck-build.list
systemd-nspawn -q --register=no -D root --bind-ro="$work/repo:/mnt/microduck-debs" \
    --setenv=DEBIAN_FRONTEND=noninteractive /bin/sh -ec '
        apt-get update
        apt-get install -y --no-install-recommends microduck-zero3w-full
        dpkg-query -W -f="\${db:Status-Status}\\n" microduck-zero3w-full | grep -qx installed
        apt-get clean'
rm root/etc/apt/sources.list.d/microduck-build.list
tar --numeric-owner --xattrs --xattrs-include='*' --acls -cpf "$base.rootfs.tar" -C root .
# Keep the service account ACL when the official guestfish recipe imports the tar.
sed '/^tar-in /s/$/ acls:true/' "$base.build-512-image" > build-image
guestfish -f build-image
xz -T0 output_512.img
mv output_512.img.xz "$out/microduck-zero3w-bookworm-b1.img.xz"
