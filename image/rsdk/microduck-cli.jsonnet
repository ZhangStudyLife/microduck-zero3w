{
    mmdebstrap+: {
        // The BSP configures DT overlays after the upstream kernel and bootloader hooks.
        'customize-hooks'+: [
            |||
                set -eu
                repo="$1/srv/local-apt-repository"
                (cd "$repo" && dpkg-scanpackages . /dev/null > Packages)
                printf 'deb [trusted=yes] file:/srv/local-apt-repository ./\n' > "$1/etc/apt/sources.list.d/microduck-build.list"
                chroot "$1" apt-get update
                DEBIAN_FRONTEND=noninteractive chroot "$1" apt-get install -y --no-install-recommends microduck-zero3w-full microduck-asr-default
                chroot "$1" apt-get clean
                rm -rf "$repo" "$1/etc/apt/preferences.d/local-apt-repository" "$1/etc/apt/sources.list.d/microduck-build.list"
            |||,
        ],
    },
}
