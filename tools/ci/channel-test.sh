#!/bin/bash
# Exercise both publication paths with the exact archives used by the installation test.
set -euo pipefail
current=$(realpath "${1:-out/current}")
previous=$(realpath "${2:-out/previous}")
version=$(dpkg-deb -f "$current"/microduck-zero3w-full_*.deb Version)
old=$(dpkg-deb -f "$previous"/microduck-zero3w-full_*.deb Version)
tag=v$version
commit=$(git rev-parse HEAD)
repo=$(realpath packaging/apt-repo)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
export GNUPGHOME="$work/gnupg" LC_ALL=C
install -d -m 0700 "$GNUPGHOME"
gpg --batch --passphrase '' --quick-generate-key 'MicroDuck channel test' ed25519 sign 1d
gpg --batch --export > key.gpg
mkdir stable
cp "$previous"/*.deb stable/
sh "$repo/build-repo.sh" stable
gpg --batch --clearsign -o stable/InRelease stable/Release
gpg --batch --armor --detach-sign -o stable/Release.gpg stable/Release
prepare() {
    python3 "$repo/channels.py" prepare "$version" "$1" "$2" "file://$work/$3" "$4" --key key.gpg "${@:5}"
}
reject() {
    local reason=$1
    shift
    if "$@" > reject.log 2>&1; then
        echo "Unexpected publication success: $*" >&2
        exit 1
    fi
    grep -F "$reason" reject.log
}
snapshot() {
    (cd "$1" && sha256sum ./*.deb InRelease Release Release.gpg Packages Packages.gz)
}
if ! dpkg --compare-versions "$version" gt "$old"; then
    reject "already stable or superseded" prepare "$tag-rc.1" "$commit" stable refused --debs "$current"
    echo "Verified publication refuses $version against stable $old." | tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"
    exit 0
fi
snapshot stable > stable.sha256
(cd "$current" && sha256sum ./*.deb) > tested.sha256
prepare "$tag-rc.1" "$commit" stable staged --debs "$current" --deploy-marker deploy-stage.txt > staged.outputs
snapshot staged | cmp stable.sha256 -
grep -Fx "source_snapshot=$(python3 "$repo/channels.py" snapshot "file://$work/stable")" staged.outputs
python3 "$repo/channels.py" snapshot "file://$work/staged" | cmp - staged/meta/deploy-stage.txt
grep -Fx "target_snapshot=$(cat staged/meta/deploy-stage.txt)" staged.outputs
(cd staged/testing && sha256sum --quiet -c ../../tested.sha256)
snapshot staged/testing > testing.sha256
# The next RC must reuse vendor bytes even if that version is only in testing.
mkdir vendor empty
cp "$current"/microduck-speech-runtime-dev_*.deb vendor/
printf 'rebuilt\n' >> vendor/microduck-speech-runtime-dev_*.deb
python3 "$repo/channels.py" reuse-vendors vendor empty "file://$work/staged" --key key.gpg
cmp vendor/microduck-speech-runtime-dev_*.deb "$current"/microduck-speech-runtime-dev_*.deb

# APT selects stable by default; subscribing to testing is an explicit choice.
mkdir -p lists/partial
for channel in staged staged/testing; do
    echo "deb [arch=arm64 signed-by=$work/key.gpg] file:$work/$channel ./"
done > sources.list
opts=(-o "Dir::Etc::sourcelist=$work/sources.list" -o Dir::Etc::sourceparts=-
      -o "Dir::State::lists=$work/lists" -o Dir::State::status=/dev/null
      -o Dir::Cache::pkgcache= -o Dir::Cache::srcpkgcache= -o APT::Architecture=arm64
      -o "APT::Sandbox::User=$(id -un)")
apt-get "${opts[@]}" update --error-on=any
apt-cache "${opts[@]}" policy microduck-zero3w-full | grep -F "Candidate: $old"
apt-cache "${opts[@]}" -o APT::Default-Release=testing policy microduck-zero3w-full | grep -F "Candidate: $version"
reject "candidate tag moved" prepare "$tag-rc.1" wrong staged moved --debs "$current"
reject "formal tag and signed candidate do not match" prepare "$tag" wrong staged mismatch
prepare "$tag-rc.1" "$commit" staged retry --debs "$current"
test ! -e retry/meta
(cd retry/testing && sha256sum --quiet -c ../../testing.sha256)
prepare "$tag" "$commit" staged promoted --deploy-marker deploy-promote.txt
python3 "$repo/channels.py" snapshot "file://$work/promoted" | cmp - promoted/meta/deploy-promote.txt
test ! -e promoted/meta/deploy-stage.txt
(cd promoted && sha256sum --quiet -c ../tested.sha256)
(cd promoted/testing && sha256sum --quiet -c ../../testing.sha256)
(cd "$previous" && sha256sum ./*.deb) > rollback.sha256
(cd promoted && sha256sum --quiet -c ../rollback.sha256)
prepare "$tag" "$commit" promoted again
snapshot promoted > promoted.sha256
(cd again && sha256sum --quiet -c ../promoted.sha256)
printf 'bad archive\n' >> staged/testing/microduck-zero3w-full_*.deb
reject 'differs from the signed Packages index' prepare "$tag" "$commit" staged corrupt
test "$(python3 "$repo/channels.py" version 0.1.3 v0.1.3-rc.2)" = 0.1.3+build2
count=$(wc -l < tested.sha256)
printf 'Verified all %d tested .deb SHA-256 values through staging and promotion; rollback archives retained.\n' "$count" |
    tee -a "${GITHUB_STEP_SUMMARY:-/dev/null}"
