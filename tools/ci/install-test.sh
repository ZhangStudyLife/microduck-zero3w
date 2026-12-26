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
cp "$previous"/*.deb "$work/repo/"
cp "$candidate"/*.deb "$work/repo/"
export GNUPGHOME="$work/gnupg"
install -d -m 0700 "$GNUPGHOME"
gpg --batch --passphrase '' --quick-generate-key 'MicroDuck install test' ed25519 sign 1d
(cd "$work/repo" && dpkg-scanpackages --multiversion . /dev/null > Packages &&
    apt-ftparchive release . > Release && gpg --batch --clearsign -o InRelease Release)
tar --numeric-owner --xattrs --xattrs-include='*' --acls -xJpf "$rootfs" -C "$work/root"
install -d "$work/root/etc/apt/keyrings"
gpg --batch --export > "$work/root/etc/apt/keyrings/microduck.gpg"
echo 'deb [signed-by=/etc/apt/keyrings/microduck.gpg] copy:/mnt/microduck-debs ./' > "$work/root/etc/apt/sources.list.d/microduck.list"
install -m 0644 tests/bridge_peer.py "$work/root/var/tmp/bridge_peer.py"
install -m 0644 tests/imu_ota.py "$work/root/var/tmp/imu_ota.py"
install -m 0644 tools/ci/daemon-test.py "$work/root/var/tmp/microduck-daemon-test.py"
systemd-nspawn -q --console=pipe --register=no -D "$work/root" --bind="$work/repo:/mnt/microduck-debs" \
    --setenv=DEBIAN_FRONTEND=noninteractive /bin/bash -se -- "$new" "$old" <<'TEST'
set -euo pipefail
new=$1 old=$2
export LC_ALL=C
apt-get update --error-on=any
# A PR built from an unchanged changelog can sort below the stable release.
printf 'Package: src:microduck\nPin: version %s\nPin-Priority: 1001\n' "$new" > /tmp/microduck-ci.pref
apt-get -o Dir::Etc::preferences=/tmp/microduck-ci.pref install -y --no-install-recommends \
    "microduck-zero3w-full=$new" "libmicroduck-dev=$new" microduck-speech-runtime-dev microduck-asr-default
python3 - <<'VOICE_DEFAULT'
import json
from pathlib import Path

config = json.loads(Path('/etc/microduck/voice.conf').read_text())
assert config['asr_primary'] == 'doubao-2.0', config['asr_primary']
assert not config.get('asr_secondary'), config.get('asr_secondary')
VOICE_DEFAULT
test "$(systemctl --root=/ get-default)" = multi-user.target
overlay=/boot/dtbo/rk3568-uart5-m1.dtbo
custom=/boot/dtbo/microduck-audio.dtbo
test -f "$overlay"
grep -Fq "$overlay" /boot/extlinux/extlinux.conf
test -f /lib/udev/rules.d/72-microduck-bridge.rules
test -x /usr/libexec/microduck/bsp/bridge-latency
grep -Fxq ListenFIFO=/run/microduck-bridge-activity /lib/systemd/system/microduck-bridge-latency.socket
tof_overlay=/boot/dtbo/tof-spi3-cs0.dtbo
test -f "$tof_overlay"
grep -Fq "$tof_overlay" /boot/extlinux/extlinux.conf
test "$(systemctl --root=/ is-enabled microduck-control.service)" = disabled
test -f /var/lib/microduck/control/joints.conf
echo '# local calibration' >> /var/lib/microduck/control/joints.conf
install_version() {
    local v=$1 name deb
    shift
    local args=() project=()
    for deb in /mnt/microduck-debs/*_"${v}"_arm64.deb; do
        name=$(dpkg-deb -f "$deb" Package)
        project+=("$name")
        args+=("$name=$v")
    done
    # Keep local calibration when package defaults change. Never let dpkg read the test script.
    apt-get -o Dpkg::Options::=--force-confold install -y --no-install-recommends \
        --allow-downgrades "$@" "${args[@]}" </dev/null
    for name in "${project[@]}"; do
        test "$(dpkg-query -W -f='${db:Status-Status} ${Version}' "$name")" = "installed $v"
    done
}
if [ "$new" != "$old" ]; then
    # The first ToF release introduces a service tied to the BSP version.
    if compgen -G "/mnt/microduck-debs/microduck-tof_${old}_arm64.deb" >/dev/null; then
        install_version "$old"
    else
        install_version "$old" microduck-tof-
    fi
fi
systemctl --root=/ set-default graphical.target
mv "$overlay" "$overlay.disabled"
mv "$custom" "$custom.disabled"
printf 'old DTBO\n' > "$custom.disabled"
sed -i 's/ttyFIQ0,115200n8/ttyFIQ0,1500000n8/g' /etc/kernel/cmdline
sed -i 's/^fps=.*/fps=17/' /etc/microduck/cam.conf
sha256sum /etc/kernel/cmdline /etc/microduck/cam.conf > /tmp/microduck-test.sha256
install_version "$new"
test -f "$tof_overlay"
grep -Fq "$tof_overlay" /boot/extlinux/extlinux.conf
grep -Fx '# local calibration' /var/lib/microduck/control/joints.conf
mv "$tof_overlay" "$tof_overlay.disabled"
install_version "$new" --reinstall
test -f "$tof_overlay.disabled"
test ! -e "$tof_overlay"
grep -Fx '# local calibration' /var/lib/microduck/control/joints.conf
test "$(systemctl --root=/ is-enabled microduck-control.service)" = disabled
test "$(systemctl --root=/ get-default)" = graphical.target
test -f "$overlay.disabled"
test ! -e "$overlay"
test ! -e "$custom"
dpkg-deb --fsys-tarfile /mnt/microduck-debs/microduck-bsp-zero3w_"$new"_arm64.deb |
    tar -xOf - ".$custom" | cmp - "$custom.disabled"
sha256sum -c /tmp/microduck-test.sha256
lib=/usr/lib/aarch64-linux-gnu
upstream=${new%%[~+]*}
grep -Fx "set(PACKAGE_VERSION \"$upstream\")" "$lib/cmake/MicroDuck/MicroDuckConfigVersion.cmake"
test -f "$lib/libmicroduck_imu.so.$upstream"
test -f "$lib/libmicroduck_bridge.so.$upstream"
test -x /usr/bin/bridgectl
test ! -e /usr/bin/s288ctl
test ! -e /usr/bin/at32-imuctl
test ! -e /boot/dtbo/s288-spi1-tx.dtbo
robotctl --help | grep -Fq "joint status"
bridgectl --help | grep -Fq "upgrade FILE.ota.zip"
test -z "$(dpkg --audit)"
for name in cam imu gamepad voice view control tof; do
    unit=$(dpkg-query -L "microduck-$name" | grep "/microduck-$name.service$")
    read -r executable _ <<< "$(sed -n 's/^ExecStart=//p' "$unit")"
    echo "$name: $executable"
    test -x "$executable"
done
groups=$(id -nG microduck)
echo "microduck groups: $groups"
for group in video render dialout input audio gpio spi spidev; do
    [[ " $groups " == *" $group "* ]] || { echo "missing group: $group" >&2; exit 1; }
done
test -x /usr/bin/microduck-selftest
test -x /usr/bin/tofctl
PYTHONPYCACHEPREFIX=/tmp/microduck-pycache python3 -m py_compile /usr/bin/microduck-selftest /usr/bin/gamepadctl /usr/bin/tofctl
gamepadctl --help | grep -Fq 'microduck-gamepad'
runuser -u microduck -- python3 -c 'import runpy; assert runpy.run_path("/usr/bin/microduck-selftest")["apt_source"]()'
test "$(microduck-asr-model | wc -l)" -eq 6
microduck-asr-model cpu-zipformer-small | grep -Fq 'cpu-zipformer-small: verified 4 installed files'
test -f /usr/share/microduck/models/voice/sherpa_zhen/encoder-epoch-13-avg-2-chunk-16-left-64.int8.onnx
test ! -e /usr/share/microduck/models/voice/sherpa_en
for cmd in gamepadctl camctl tofctl fridayctl robotctl microduck-selftest microduck-asr-model \
    bridgectl micctl speakerctl doubao-asrctl asrctl; do
    comp=/usr/share/bash-completion/completions/$cmd
    test -f "$comp"
    test ! -x "$comp"
    bash -n "$comp"
done
bash -c '
    set -euo pipefail
    check_comp() {
        local cmd=$1 expected=$2 fn
        shift 2
        source "/usr/share/bash-completion/completions/$cmd"
        fn=$(complete -p "$cmd" | sed -n "s/.*-F \([^ ]*\).*/\1/p")
        COMP_WORDS=("$@")
        COMP_CWORD=$((${#COMP_WORDS[@]} - 1))
        COMPREPLY=()
        "$fn"
        printf "%s\n" "${COMPREPLY[@]}" | grep -Fxq -- "$expected"
    }
    check_comp gamepadctl status gamepadctl sta
    check_comp gamepadctl --re-pair gamepadctl pair --r
    check_comp camctl h265 camctl set --codec h2
    check_comp tofctl wake tofctl wak
    check_comp fridayctl watch fridayctl wa
    check_comp fridayctl vad fridayctl va
    check_comp robotctl right_ankle robotctl joint status right_a
    check_comp microduck-selftest --offline microduck-selftest --o
    check_comp microduck-asr-model cpu-paraformer microduck-asr-model cpu-p
    check_comp microduck-asr-model --mirror microduck-asr-model --m
    check_comp bridgectl version bridgectl ver
    check_comp bridgectl upgrade bridgectl up
    check_comp bridgectl gyro bridgectl calibrate gy
    check_comp bridgectl 100 bridgectl rate 1
    check_comp bridgectl --apply bridgectl upgrade demo.ota.zip --a
'
test -r /etc/microduck/secrets.env.example
test -r /etc/microduck/gamepad.conf.example
grep -Fx 'After=rsetup-hciattach@ttyS1.service' /lib/systemd/system/bluetooth.service.d/after-aic8800.conf
grep -Fx 'After=bluetooth.service aic8800-bt-nosniff.service' /lib/systemd/system/microduck-gamepad.service
grep -Fx 'wifi.powersave = 2' /usr/lib/NetworkManager/conf.d/50-microduck-wifi-powersave.conf
grep -Fx 'RuntimeWatchdogSec=30s' /usr/lib/systemd/system.conf.d/50-microduck-watchdog.conf
journal=/usr/lib/systemd/journald.conf.d/50-microduck-limits.conf
grep -Fx 'Storage=persistent' "$journal"
grep -Fx 'SystemMaxUse=200M' "$journal"
grep -Fx 'RuntimeMaxUse=64M' "$journal"

# nspawn command mode does not run systemd's RuntimeDirectory setup.
install -d -m 0750 -o microduck -g microduck /run/microduck/{cam,imu,tof,view}
runuser -u microduck -- python3 /var/tmp/microduck-daemon-test.py

# Use the same signed index. Alter one byte of the archive on the repository side.
apt-get clean
python3 - "/mnt/microduck-debs/microduck-imu_${new}_arm64.deb" <<'CORRUPT'
import sys
with open(sys.argv[1], "r+b") as package:
    package.seek(-1, 2)
    byte = package.read(1)
    package.seek(-1, 2)
    package.write(bytes([byte[0] ^ 1]))
CORRUPT
before=$(stat -c %s /var/log/dpkg.log)
if apt-get install -y --reinstall "microduck-imu=$new" >/tmp/reject.log 2>&1; then
    echo "APT accepted an archive that differs from the signed index" >&2
    exit 1
fi
cat /tmp/reject.log
grep -F 'Hash Sum mismatch' /tmp/reject.log
test "$(stat -c %s /var/log/dpkg.log)" = "$before"
test "$(dpkg-query -W -f='${Version}' microduck-imu)" = "$new"
TEST
