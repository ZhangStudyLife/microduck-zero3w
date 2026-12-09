#!/bin/sh
set -eu

here=$(dirname "$(realpath "$0")")
debs=$(realpath "${1:?usage: build-from-official-rootfs.sh DEBS_DIR OUTPUT_DIR}")
out=$(realpath -m "${2:?missing output directory}")
test "$(id -u)" = 0
mkdir -p "$out"
work=$(mktemp -d "$out/.rootfs.XXXXXX")
cd "$work"
loop=
cleanup() {
    if mountpoint -q root; then umount -R root || return 1; fi
    if [ -n "$loop" ]; then losetup -d "$loop" || return 1; fi
    rm -rf "$work"
}
trap cleanup EXIT

read -r digest url <<EOF
$(awk '/\.output_512\.img\.xz$/ {print; exit}' "$here/base.lock")
EOF
curl -fL --retry 2 "$url" -o official.img.xz
printf '%s  official.img.xz\n' "$digest" | sha512sum -c -
xz -d official.img.xz
# Radxa stores the Rockchip loader between LBA 64 and the first partition.
bootloader_hash() { dd if=official.img bs=512 skip=64 count=32704 status=none | sha256sum; }
loader=$(bootloader_hash)
truncate -s +1G official.img
sgdisk -e official.img
growpart official.img 3
loop=$(losetup --find --show --partscan official.img)
udevadm settle
e2fsck -pf "${loop}p3" || [ "$?" -eq 1 ]
resize2fs "${loop}p3"
mkdir root repo
mount "${loop}p3" root
mount "${loop}p1" root/config
mount "${loop}p2" root/boot/efi

cp "$debs"/*.deb repo/
(cd repo && dpkg-scanpackages . /dev/null > Packages)
echo 'deb [trusted=yes] file:/mnt/microduck-debs ./' > root/etc/apt/sources.list.d/microduck-build.list
systemd-nspawn -q --register=no -D root --bind-ro="$work/repo:/mnt/microduck-debs" \
    --console=pipe --setenv=DEBIAN_FRONTEND=noninteractive /bin/sh -se <<'INSTALL'
apt-get update --error-on=any
apt-get install -y --no-install-recommends microduck-zero3w-full microduck-asr-default
apt-get clean
INSTALL
rm root/etc/apt/sources.list.d/microduck-build.list
install -D -m 0644 "$here/../packaging/apt-repo/microduck.gpg" root/etc/apt/keyrings/microduck.gpg
echo 'deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/ ./' > root/etc/apt/sources.list.d/microduck.list
umount -R root
losetup -d "$loop"

loop=$(losetup --find --show --read-only --partscan official.img)
udevadm settle
mount -o ro,noload "${loop}p3" root
uuid=$(blkid -s UUID -o value "${loop}p3")
grep -F "UUID=$uuid / ext4" root/etc/fstab
grep -F "root=UUID=$uuid" root/boot/extlinux/extlinux.conf
for deb in "$debs"/*.deb; do
    name=$(dpkg-deb -f "$deb" Package)
    version=$(dpkg-deb -f "$deb" Version)
    test "$(dpkg-query --admindir="$work/root/var/lib/dpkg" -W -f='${db:Status-Status} ${Version}' "$name")" = "installed $version"
done
for service in cam gamepad imu voice view; do systemctl --root="$work/root" is-enabled "microduck-$service.service"; done
test "$(systemctl --root="$work/root" is-enabled microduck-control.service)" = disabled
test -x root/usr/libexec/microduck/robotd
cmp root/var/lib/microduck/control/joints.conf "$here/../daemons/control/joints.conf"
umount root
losetup -d "$loop"
loop=
sgdisk -v official.img | grep -F 'No problems found'
test "$(bootloader_hash)" = "$loader"
echo "Verified installed package versions, boot UUID, Rockchip loader and service defaults"
xz -T0 official.img
mv official.img.xz "$out/microduck-zero3w-bookworm-b1.img.xz"
