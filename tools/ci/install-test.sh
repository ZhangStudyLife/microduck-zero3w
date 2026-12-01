#!/bin/bash
# Run on the native ARM64 runner against the same Radxa filesystem used for images.
set -euo pipefail
rootfs=$(realpath "$1")
candidate=$(realpath "$2")
previous=$(realpath "$3")
new=$(dpkg-deb -f "$candidate"/microduck-zero3w-full_*.deb Version)
old=$(dpkg-deb -f "$previous"/microduck-zero3w-full_*.deb Version)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/root" "$work/repo"
chmod 0755 "$work/repo"
cp "$candidate"/*.deb "$work/repo/"
# For shared version numbers use the original published bytes.
cp "$previous"/*.deb "$work/repo/"
(cd "$work/repo" && dpkg-scanpackages --multiversion . /dev/null > Packages)
tar --numeric-owner --xattrs --xattrs-include='*' --acls -xJpf "$rootfs" -C "$work/root"
echo 'deb [trusted=yes] file:/mnt/microduck-debs ./' > "$work/root/etc/apt/sources.list.d/microduck-test.list"
systemd-nspawn -q --console=pipe --register=no -D "$work/root" --bind-ro="$work/repo:/mnt/microduck-debs" \
    --setenv=DEBIAN_FRONTEND=noninteractive /bin/bash -se -- "$new" "$old" <<'TEST'
set -euo pipefail
new=$1 old=$2
apt-get update
apt-get install -y --no-install-recommends "microduck-zero3w-full=$new" "libmicroduck-dev=$new" microduck-speech-runtime-dev
test "$(systemctl --root=/ get-default)" = multi-user.target
overlay=/boot/dtbo/rk3568-uart3-m0.dtbo
custom=/boot/dtbo/microduck-audio.dtbo
test -f "$overlay"
mapfile -t project < <(dpkg-query -W -f='${Package} ${Version}\n' 'microduck-*' 'libmicroduck*' | awk -v v="$new" '$2==v {print $1}')
test "${#project[@]}" -eq 10
install_version() {
    local v=$1 name
    local args=()
    for name in "${project[@]}"; do args+=("$name=$v"); done
    apt-get install -y --no-install-recommends --allow-downgrades "${args[@]}"
    for name in "${project[@]}"; do
        test "$(dpkg-query -W -f='${db:Status-Status} ${Version}' "$name")" = "installed $v"
    done
}
install_version "$old"
systemctl --root=/ set-default graphical.target
mv "$overlay" "$overlay.disabled"
mv "$custom" "$custom.disabled"
printf 'old DTBO\n' > "$custom.disabled"
sed -i 's/ttyFIQ0,115200n8/ttyFIQ0,1500000n8/g' /etc/kernel/cmdline
echo '# local settings' >> /etc/microduck/cam.conf
sha256sum /etc/kernel/cmdline /etc/microduck/cam.conf > /tmp/microduck-test.sha256
install_version "$new"
test "$(systemctl --root=/ get-default)" = graphical.target
test -f "$overlay.disabled"
test ! -e "$overlay"
test ! -e "$custom"
dpkg-deb --fsys-tarfile /mnt/microduck-debs/microduck-bsp-zero3w_"$new"_arm64.deb |
    tar -xOf - ".$custom" | cmp - "$custom.disabled"
sha256sum -c /tmp/microduck-test.sha256
lib=/usr/lib/aarch64-linux-gnu
grep -Fx "set(PACKAGE_VERSION \"${new%%~*}\")" "$lib/cmake/MicroDuck/MicroDuckConfigVersion.cmake"
test -f "$lib/libmicroduck_imu.so.${new%%~*}"
test -z "$(dpkg --audit)"
TEST
