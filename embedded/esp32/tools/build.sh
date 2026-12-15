#!/bin/bash
# Private, verified, freezable firmware build (M003-B).
#
#   tools/build.sh VERSION [--overlay FILE]... [--configure-only] [--root DIR]
#
# VERSION is 5.5.6 or 6.0.2 and must match the ESP-IDF already activated in
# this shell (one SDK per shell, see docs/esp32.md section 8).
#
# What it guarantees:
#  - umask 077; the build directory is NEW (never reused) and mode 700, with its
#    own NEW sdkconfig inside it. Kconfig defaults never replace a value that an
#    existing sdkconfig holds, so reuse could keep old credentials.
#  - the effective Wi-Fi SSID and password, in sdkconfig and in
#    config/sdkconfig.h, are compared with the inputs (sdkconfig.local, or
#    "empty" if there is none). Only OK or MISMATCH is printed, never a value.
#    A mismatch aborts.
#  - after the build, sdkconfig is unchanged, and the images are frozen with a
#    manifest (freeze.sh). Flashing uses the frozen files and never rebuilds.
#
# Environment: E9P_LOCAL (path of the credentials file, default
# esp32/sdkconfig.local; a missing file means "no credentials").
set -eu
umask 077
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
proj=$(cd "$here/.." && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"

ver=${1:-}; [ -n "$ver" ] || die "usage: build.sh 5.5.6|6.0.2 [--overlay FILE]... [--configure-only] [--root DIR]"
shift
case "$ver" in 5.5.6|6.0.2) ;; *) die "unsupported SDK version '$ver'" ;; esac
overlays=(); configure_only=0; root=${E9P_BUILD_ROOT:-$proj/builds}
while [ $# -gt 0 ]; do
    case "$1" in
        --overlay) [ $# -ge 2 ] || die "--overlay needs a file"; overlays+=("$2"); shift 2 ;;
        --configure-only) configure_only=1; shift ;;
        --root) [ $# -ge 2 ] || die "--root needs a directory"; root=$2; shift 2 ;;
        *) die "unknown argument '$1'" ;;
    esac
done

command -v idf.py >/dev/null || die "idf.py not found: activate the ESP-IDF $ver environment first"
active=$(idf.py --version 2>/dev/null | grep -o 'v[0-9][0-9.]*' | head -1 || true)
[ "$active" = "v$ver" ] || die "the active ESP-IDF is '${active:-unknown}', not v$ver"

local_cfg=$(realpath -m "${E9P_LOCAL:-$proj/sdkconfig.local}")
want_ssid=''; want_pass=''; have_creds=absent
if [ -f "$local_cfg" ]; then
    want_ssid=$(kconfig_get "$local_cfg" CONFIG_E9P_WIFI_SSID) || die "sdkconfig.local: SSID line is duplicated or has a backslash or quote"
    want_pass=$(kconfig_get "$local_cfg" CONFIG_E9P_WIFI_PASSWORD) || die "sdkconfig.local: password line is duplicated or has a backslash or quote"
    if [ -n "$want_ssid" ] || [ -n "$want_pass" ]; then have_creds=present; fi
fi

mkdir -p -m 700 "$root"
chmod 700 "$root"
stamp=$(date -u +%Y%m%dT%H%M%SZ)
bdir="$root/$ver-$stamp-$$-$RANDOM"
mkdir -m 700 "$bdir" || die "build directory already exists: $bdir"   # never reuse
chmod 700 "$bdir"

defaults="sdkconfig.defaults"
for o in "${overlays[@]+"${overlays[@]}"}"; do defaults="$defaults;$o"; done

cd "$proj"
run_idf() { idf.py -B "$bdir" -DSDKCONFIG="$bdir/sdkconfig" -DSDKCONFIG_DEFAULTS="$defaults" \
                   -DE9P_LOCAL_CONFIG="$local_cfg" -DIDF_TARGET=esp32s3 "$@"; }

echo "build dir: $bdir (new, mode 700); credentials in inputs: $have_creds"
run_idf reconfigure >"$bdir/configure.log" 2>&1 || { tail -20 "$bdir/configure.log" | sed 's/^/  | /' >&2; die "configure failed (log: $bdir/configure.log)"; }

verify_effective() { # label
    local f got
    for f in sdkconfig; do
        got=$(kconfig_get "$bdir/$f" CONFIG_E9P_WIFI_SSID) || return 1
        [ "$got" = "$want_ssid" ] || return 1
        got=$(kconfig_get "$bdir/$f" CONFIG_E9P_WIFI_PASSWORD) || return 1
        [ "$got" = "$want_pass" ] || return 1
    done
    got=$(cheader_get "$bdir/config/sdkconfig.h" CONFIG_E9P_WIFI_SSID) || return 1
    [ "$got" = "$want_ssid" ] || return 1
    got=$(cheader_get "$bdir/config/sdkconfig.h" CONFIG_E9P_WIFI_PASSWORD) || return 1
    [ "$got" = "$want_pass" ] || return 1
}
verify_effective || die "MISMATCH: the effective Wi-Fi configuration differs from the inputs (values not shown). Build directory kept for inspection: $bdir"
echo "config check: OK (effective SSID and password match the inputs; credentials $have_creds)"
before=$(sha256_of "$bdir/sdkconfig")

if [ "$configure_only" -eq 1 ]; then
    echo "configure-only: done"
    echo "$bdir"
    exit 0
fi

run_idf build >"$bdir/build.log" 2>&1 || { tail -30 "$bdir/build.log" | sed 's/^/  | /' >&2; die "build failed (log: $bdir/build.log)"; }
[ "$(sha256_of "$bdir/sdkconfig")" = "$before" ] || die "sdkconfig changed during the build"
verify_effective || die "MISMATCH after the build (values not shown)"
echo "config check after build: OK"
chmod -R go-rwx "$bdir"

"$here/freeze.sh" "$bdir" --credentials "$have_creds" --sdk "$ver"
echo "$bdir"
