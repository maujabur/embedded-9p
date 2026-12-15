#!/bin/bash
# Flash FROZEN images (M003-B). Never builds, never calls idf.py.
#
#   tools/flash.sh --manifest FROZEN/manifest.txt --authorize SHA256 \
#                  --port PORT --expect-serial SERIAL [--execute]
#
# Default is a DRY RUN: it verifies everything and prints the exact commands,
# touching nothing, not even the port. --execute performs the two commands. It
# is meant to be run only after 00i's explicit release for THIS manifest; the
# token --authorize must equal the SHA-256 of the manifest file, so a release
# names one set of images and one argument list.
#
# Checks, all before any serial access:
#  - the manifest hash equals the token; the manifest has exactly the known keys;
#  - every image exists next to the manifest, is a regular file, and its size and
#    SHA-256 equal the manifest's;
#  - the active esptool version equals the one recorded;
#  - PORT is a symlink in /dev/serial/by-id (the stable name), its name contains
#    SERIAL (the board's USB serial, e.g. the MAC), it resolves to a character
#    device, and no other process holds it open.
# Then: write_flash with the recorded settings and offsets, followed by
# verify_flash (reads the flash back and compares it with the same files). No
# erase command is ever issued. Both commands reset the board (before/after
# reset are recorded in the manifest); with the stub, esptool also runs a
# loader in RAM.
#
# Overrides for tests only: E9P_BY_ID_DIR (default /dev/serial/by-id),
# E9P_ESPTOOL (default "python -m esptool"), E9P_ESPTOOL_VERSION.
set -eu
umask 077
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

manifest=; token=; port=; serial=; execute=0
while [ $# -gt 0 ]; do
    case "$1" in
        --manifest) manifest=${2:-}; shift 2 ;;
        --authorize) token=${2:-}; shift 2 ;;
        --port) port=${2:-}; shift 2 ;;
        --expect-serial) serial=${2:-}; shift 2 ;;
        --execute) execute=1; shift ;;
        *) die "unknown argument '$1'" ;;
    esac
done
[ -f "$manifest" ] && [ -n "$token" ] && [ -n "$port" ] && [ -n "$serial" ] ||
    die "usage: flash.sh --manifest FILE --authorize SHA256 --port PORT --expect-serial SERIAL [--execute]"
[ ! -L "$manifest" ] || die "the manifest is a symlink"
dir=$(cd "$(dirname "$manifest")" && pwd)

[ "$(sha256_of "$manifest")" = "$token" ] || die "the manifest SHA-256 does not match the authorization token"

declare -A kv=()
files=()
while IFS= read -r line; do
    case "$line" in ''|'#'*) continue ;; esac
    [[ "$line" =~ ^([a-z_0-9]+)=(.*)$ ]] || die "malformed manifest line"
    k=${BASH_REMATCH[1]}; v=${BASH_REMATCH[2]}
    if [ "$k" = file ]; then files+=("$v"); continue; fi
    [ -z "${kv[$k]+x}" ] || die "duplicate manifest key '$k'"
    kv[$k]=$v
done < "$manifest"
for k in manifest_version project chip sdk idf_version toolchain esptool_version esptool_style \
         flash_mode flash_freq flash_size before_reset after_reset baud stub credentials \
         inputs_sha256 git_commit git_dirty; do
    [ -n "${kv[$k]+x}" ] || die "manifest lacks '$k'"
done
[ "${#kv[@]}" -eq 19 ] || die "manifest has unknown keys"
[ "${kv[manifest_version]}" = 1 ] && [ "${kv[project]}" = e9p_esp32 ] && [ "${kv[chip]}" = esp32s3 ] || die "not an e9p esp32s3 manifest"
[[ "${kv[flash_mode]}${kv[flash_freq]}${kv[flash_size]}" =~ ^[A-Za-z0-9]+$ ]] || die "odd flash settings"
[[ "${kv[baud]}" =~ ^[0-9]+$ ]] || die "odd baud"
[ "${kv[before_reset]}" = default_reset ] && [ "${kv[after_reset]}" = hard_reset ] || die "unexpected reset policy"
[ "${#files[@]}" -eq 3 ] || die "manifest must list exactly 3 images"

# EXACTLY these three address/file pairs, each once, and nothing else. An offset
# is compared as text, so 0X8000, 0x08000 or 0x8000 with another name are all
# refused, as are a pair listed twice, an address used for two files, a file at
# two addresses, a missing pair or a fourth one.
declare -A seen=()
args=()
for f in "${files[@]}"; do
    [[ "$f" =~ ^(0x0|0x8000|0x10000)\ (bootloader\.bin|partition-table\.bin|app\.bin)\ ([0-9]+)\ ([0-9a-f]{64})$ ]] ||
        die "malformed or unexpected file entry (only the exact address/file pairs are accepted)"
    off=${BASH_REMATCH[1]}; name=${BASH_REMATCH[2]}; size=${BASH_REMATCH[3]}; sum=${BASH_REMATCH[4]}
    case "$off $name" in
        "0x0 bootloader.bin"|"0x8000 partition-table.bin"|"0x10000 app.bin") ;;
        *) die "image $name does not belong at address $off" ;;
    esac
    [ -z "${seen[$off]+x}" ] || die "address $off appears twice"
    [ -z "${seen[$name]+x}" ] || die "image $name appears twice"
    seen[$off]=1; seen[$name]=1
    [ -f "$dir/$name" ] && [ ! -L "$dir/$name" ] || die "image $name missing or not a regular file"
    [ "$(stat -c %s "$dir/$name")" = "$size" ] || die "size of $name differs from the manifest"
    [ "$(sha256_of "$dir/$name")" = "$sum" ] || die "SHA-256 of $name differs from the manifest"
    args+=("$off" "$dir/$name")
done
# Three entries, each an allowed pair, no address and no file twice: that is
# all three pairs. Canonical order whatever the order of the manifest lines
args=(0x0 "$dir/bootloader.bin" 0x8000 "$dir/partition-table.bin" 0x10000 "$dir/app.bin")
echo "manifest and images verified (sdk ${kv[sdk]}, credentials ${kv[credentials]}, commit ${kv[git_commit]:0:12}, dirty ${kv[git_dirty]})"

esptool=${E9P_ESPTOOL:-python -m esptool}
have=${E9P_ESPTOOL_VERSION:-$($esptool version 2>/dev/null | grep -o '[0-9][0-9]*\.[0-9][0-9.]*' | head -1 || true)}
[ "$have" = "${kv[esptool_version]}" ] || die "esptool version '${have:-unknown}' differs from the manifest's '${kv[esptool_version]}': activate the SDK that built it"

if [ "${kv[esptool_style]}" = underscore ]; then
    s_before=--before; wf=write_flash; vf=verify_flash
    o_mode=--flash_mode; o_freq=--flash_freq; o_size=--flash_size
else
    s_before=--before; wf=write-flash; vf=verify-flash
    o_mode=--flash-mode; o_freq=--flash-freq; o_size=--flash-size
fi
before=${kv[before_reset]}; after=${kv[after_reset]}
if [ "${kv[esptool_style]}" = hyphen ]; then before=${before//_/-}; after=${after//_/-}; fi
stubflag=(); [ "${kv[stub]}" = no ] && stubflag=(--no-stub)
common=(--chip "${kv[chip]}" -p "$port" "${stubflag[@]+"${stubflag[@]}"}")
cmd_write=($esptool "${common[@]}" -b "${kv[baud]}" $s_before "$before" --after "$after" "$wf" \
           "$o_mode" "${kv[flash_mode]}" "$o_freq" "${kv[flash_freq]}" "$o_size" "${kv[flash_size]}" "${args[@]}")
cmd_verify=($esptool "${common[@]}" -b "${kv[baud]}" $s_before "$before" --after "$after" "$vf" "${args[@]}")

# ---- the port: stable name, expected serial, character device, exclusive ----
byid=${E9P_BY_ID_DIR:-/dev/serial/by-id}
case "$port" in "$byid"/*) ;; *) die "the port must be a $byid/ name, not a /dev/ttyACM* number" ;; esac
case "${port##*/}" in *"$serial"*) ;; *) die "the port name does not contain the expected serial" ;; esac

printf 'commands (not run unless --execute):\n  %s\n  %s\n' "${cmd_write[*]}" "${cmd_verify[*]}"
if [ "$execute" -ne 1 ]; then
    echo "dry run: nothing was touched, the port was not opened"
    exit 0
fi

[ -L "$port" ] || die "port $port is not a symlink in by-id"
dev=$(readlink -f "$port")
[ -c "$dev" ] || die "$dev is not a character device"
busy=0
for fd in /proc/[0-9]*/fd/*; do
    [ "${fd#/proc/$$/}" = "$fd" ] || continue
    [ "$(readlink "$fd" 2>/dev/null || true)" = "$dev" ] && { busy=1; break; }
done
[ "$busy" -eq 0 ] || die "another process holds $dev open"

echo "EXECUTING: this resets the board and writes flash"
"${cmd_write[@]}"
"${cmd_verify[@]}"
echo "write and verify finished"
