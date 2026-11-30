#!/bin/sh
set -eu

printf 'hostname='
hostname
printf 'boot_id='
cat /proc/sys/kernel/random/boot_id
printf 'kernel='
uname -r
awk '{print "uptime_s=" $1}' /proc/uptime

if test -d /sys/class/net/wlan0; then
    echo wlan_present=yes
    iw dev wlan0 link | awk '/SSID:/ {sub(/^[[:space:]]*SSID: /, "ssid=");print} /signal:/ {print "signal_dbm=" $2} /freq:/ {print "freq_mhz=" $2}'
    iw dev wlan0 get power_save | awk '{print "powersave=" $NF}'
    ip -o -4 addr show dev wlan0 scope global | awk '{print "ipv4=" $4}'
    ip -4 route show default dev wlan0 | awk '/^default via/ {print "gateway=" $3}'
else
    echo wlan_present=no
fi

if timeout 5 hciconfig hci0 version 2>&1; then echo hci_reply=yes; else echo hci_reply=no; fi
printf 'reset_result='
systemctl show rsetup-aic8800-reset@ttyS1.service -p Result --value
bluetoothctl info "$(sed -n 's/^address=//p' /etc/microduck/gamepad.conf)" | awk '/(Paired|Bonded|Trusted|Connected):/ {key=tolower($1); sub(/:$/, "", key);print "pad_" key "=" $2}'
timeout 3 /usr/bin/gamepadctl raw-status 2>/dev/null | awk '{print "gamepad=" $1 " " $2}'

echo 'boot_events:'
journalctl -b -u NetworkManager -u wpa_supplicant -u rsetup-aic8800-reset@ttyS1 -o short-monotonic --no-pager |
    grep -E 'CTRL-EVENT-(CONNECTED|DISCONNECTED|SSID-TEMP-DISABLED)|dhcp4 \(wlan0\):.*address|wlan0.*(activated|failed|supplicant|carrier)|bt_test > (EVENT|04 0E)|acknowledge HCI Reset' | tail -28
journalctl -b -k -o short-monotonic --no-pager |
    grep -Ei 'hci[0-9].*(timeout|Opcode.*failed)|aic.*(bus down|queue crash|timeout|failed)|mmc[0-9].*(timeout|error)' | tail -20
