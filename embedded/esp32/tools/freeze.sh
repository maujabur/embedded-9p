#!/bin/bash
# Freeze a finished build for flashing (M003-B).
#
#   tools/freeze.sh BUILD_DIR [--credentials present|absent] [--sdk VERSION]
#
# Copies the bootloader, the partition table and the application into
# BUILD_DIR/frozen/ (mode 400) and writes frozen/manifest.txt (mode 400) with
# their sizes and SHA-256, the flash arguments, the tool versions and the Git
# state. Prints the SHA-256 of the manifest: that value is what 00i authorizes,
# and what flash.sh requires. After this point nothing is rebuilt: flash.sh uses
# only these files.
#
# The images contain the Wi-Fi credentials when `credentials=present`. The
# manifest does not: it only says whether they are present.
#
# Test and bench overrides (all optional): E9P_IDF_VERSION, E9P_ESPTOOL_VERSION,
# E9P_TOOLCHAIN, E9P_STUB (yes|no, default yes: the SDK's own default).
set -eu
umask 077
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

bdir=${1:-}; [ -d "$bdir" ] || die "usage: freeze.sh BUILD_DIR [--credentials present|absent] [--sdk VERSION]"
shift
creds=unknown; sdk=unknown
while [ $# -gt 0 ]; do
    case "$1" in
        --credentials) creds=$2; shift 2 ;;
        --sdk) sdk=$2; shift 2 ;;
        *) die "unknown argument '$1'" ;;
    esac
done
case "$creds" in present|absent|unknown) ;; *) die "bad --credentials" ;; esac
bdir=$(cd "$bdir" && pwd)
[ ! -e "$bdir/frozen" ] || die "$bdir/frozen already exists: a frozen build is never overwritten"

fa="$bdir/flash_args"
[ -f "$fa" ] || die "no flash_args in $bdir: build first"
# flash_args: one line of settings, then "offset path" lines. Accept both the
# underscore (5.5.6) and hyphen (6.0.2) spellings; normalise.
settings=$(head -1 "$fa")
mode=; freq=; size=
set -- $settings
while [ $# -gt 0 ]; do
    case "$1" in
        --flash_mode|--flash-mode) mode=$2 ;;
        --flash_freq|--flash-freq) freq=$2 ;;
        --flash_size|--flash-size) size=$2 ;;
        *) die "unexpected flash setting '$1'" ;;
    esac
    shift 2
done
[ -n "$mode" ] && [ -n "$freq" ] && [ -n "$size" ] || die "incomplete flash settings"
[[ "$mode$freq$size" =~ ^[A-Za-z0-9]+$ ]] || die "odd characters in flash settings"

declare -A src=()
while read -r off path; do
    [ -n "$off" ] || continue
    [[ "$off" =~ ^0x[0-9a-fA-F]+$ ]] || die "bad offset '$off'"
    src[$off]=$path
done < <(tail -n +2 "$fa")
[ "${#src[@]}" -eq 3 ] || die "expected exactly 3 flash files (bootloader, partition table, app), found ${#src[@]}"
[ "${src[0x0]:-}" = bootloader/bootloader.bin ] || die "unexpected image at 0x0"
[ "${src[0x8000]:-}" = partition_table/partition-table.bin ] || die "unexpected image at 0x8000"
[ "${src[0x10000]:-}" = e9p_esp32.bin ] || die "unexpected image at 0x10000"

mkdir -m 700 "$bdir/frozen"
cp -- "$bdir/bootloader/bootloader.bin" "$bdir/frozen/bootloader.bin"
cp -- "$bdir/partition_table/partition-table.bin" "$bdir/frozen/partition-table.bin"
cp -- "$bdir/e9p_esp32.bin" "$bdir/frozen/app.bin"

idf_version=${E9P_IDF_VERSION:-$(idf.py --version 2>/dev/null | grep -o 'v[0-9][0-9.]*' | head -1 || true)}
esptool_version=${E9P_ESPTOOL_VERSION:-$(python -m esptool version 2>/dev/null | grep -o '[0-9][0-9]*\.[0-9][0-9.]*' | head -1 || true)}
toolchain=${E9P_TOOLCHAIN:-$(xtensa-esp32s3-elf-gcc --version 2>/dev/null | head -1 || true)}
[ -n "$idf_version" ] && [ -n "$esptool_version" ] || die "cannot determine the ESP-IDF and esptool versions (activate the SDK)"
case "${esptool_version%%.*}" in 4) style=underscore ;; *) style=hyphen ;; esac
stub=${E9P_STUB:-yes}; case "$stub" in yes|no) ;; *) die "E9P_STUB must be yes or no" ;; esac
inputs_fp=$(cat "$bdir/e9p_inputs.sha256" 2>/dev/null || echo none)
commit=$(git -C "$here" rev-parse HEAD 2>/dev/null || echo unknown)
if [ -n "$(git -C "$here" status --porcelain 2>/dev/null)" ]; then dirty=yes; else dirty=no; fi

m="$bdir/frozen/manifest.txt"
{
    echo "# e9p flash manifest. PRIVATE: the images hold the Wi-Fi credentials when credentials=present."
    echo "manifest_version=1"
    echo "project=e9p_esp32"
    echo "chip=esp32s3"
    echo "sdk=$sdk"
    echo "idf_version=$idf_version"
    echo "toolchain=$toolchain"
    echo "esptool_version=$esptool_version"
    echo "esptool_style=$style"
    echo "flash_mode=$mode"
    echo "flash_freq=$freq"
    echo "flash_size=$size"
    echo "before_reset=default_reset"
    echo "after_reset=hard_reset"
    echo "baud=460800"
    echo "stub=$stub"
    echo "credentials=$creds"
    echo "inputs_sha256=$inputs_fp"
    echo "git_commit=$commit"
    echo "git_dirty=$dirty"
    for pair in "0x0 bootloader.bin" "0x8000 partition-table.bin" "0x10000 app.bin"; do
        set -- $pair
        echo "file=$1 $2 $(stat -c %s "$bdir/frozen/$2") $(sha256_of "$bdir/frozen/$2")"
    done
} > "$m"
chmod 400 "$bdir/frozen"/*.bin "$m"
chmod 500 "$bdir/frozen"
echo "frozen: $bdir/frozen"
echo "manifest sha256 (the authorization token): $(sha256_of "$m")"
