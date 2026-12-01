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
            curl -fL --retry 2 "$url" -o "$file"
            printf '%s  %s\n' "$digest" "$file" | sha512sum -c - ;;
    esac
done < "$lock"

mkdir root repo
tar --numeric-owner --xattrs --xattrs-include='*' --acls -xJpf "$base.rootfs.tar.xz" -C root
rm "$base.rootfs.tar.xz"
cp "$debs"/*.deb repo/
(cd repo && dpkg-scanpackages . /dev/null > Packages)
chmod 0755 repo
printf 'deb [trusted=yes] file:/mnt/microduck-debs ./\n' > root/etc/apt/sources.list.d/microduck-build.list
systemd-nspawn -q --register=no -D root --bind-ro="$work/repo:/mnt/microduck-debs" \
    --console=pipe --setenv=DEBIAN_FRONTEND=noninteractive /bin/sh -se <<'INSTALL'
apt-get update --error-on=any
apt-get install -y --no-install-recommends microduck-zero3w-full
dpkg-query -W -f='${db:Status-Status}\n' microduck-zero3w-full | grep -qx installed
apt-get clean
INSTALL
rm root/etc/apt/sources.list.d/microduck-build.list
install -D -m 0644 "$(dirname "$lock")/../packaging/apt-repo/microduck.gpg" root/etc/apt/keyrings/microduck.gpg
echo 'deb [signed-by=/etc/apt/keyrings/microduck.gpg] https://zhangstudylife.github.io/microduck-zero3w/ ./' > root/etc/apt/sources.list.d/microduck.list
tar --numeric-owner --xattrs --xattrs-include='*' --acls -cpf "$base.rootfs.tar" -C root .
rm -rf root repo
# Keep the service account ACL when the official guestfish recipe imports the tar.
sed '/^tar-in /s/$/ acls:true/' "$base.build-512-image" > build-image
guestfish -f build-image
rm "$base.rootfs.tar"

# Reopen the finished disk and verify the installed state and boot UUID.
sgdisk -v output_512.img | grep -F 'No problems found'
mkdir installed
guestfish --ro --format=raw -a output_512.img -m /dev/sda3:/:ro <<'CHECK'
vfs-uuid /dev/sda3 | cat > root.uuid
download /etc/fstab image.fstab
download /boot/extlinux/extlinux.conf image.extlinux
download /var/lib/dpkg/status installed/status
download /var/lib/microduck/control/joints.conf image.joints
copy-out /etc/systemd/system/multi-user.target.wants .
CHECK
uuid=$(cat root.uuid)
grep -F "UUID=$uuid / ext4" image.fstab
grep -F "root=UUID=$uuid" image.extlinux
for deb in "$debs"/*.deb; do
    name=$(dpkg-deb -f "$deb" Package)
    version=$(dpkg-deb -f "$deb" Version)
    test "$(dpkg-query --admindir="$work/installed" -W -f='${db:Status-Status} ${Version}' "$name")" = "installed $version"
done
for service in cam gamepad imu voice view; do test -L "multi-user.target.wants/microduck-$service.service"; done
test ! -L multi-user.target.wants/microduck-control.service
cmp image.joints "$(dirname "$lock")/../daemons/control/joints.conf"
xz -T0 output_512.img
mv output_512.img.xz "$out/microduck-zero3w-bookworm-b1.img.xz"
