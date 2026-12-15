#!/bin/bash
# Configuration-control tests with FICTITIOUS credentials (M003-B). Needs the
# ESP-IDF environment of the version under test to be active in this shell.
# Configure only: no firmware is built, nothing is flashed, no serial access.
#   . <activate SDK>; tools/test_config.sh 5.5.6
set -u
umask 077
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
proj=$(cd "$here/.." && pwd)
ver=${1:?usage: test_config.sh VERSION}
root=$(mktemp -d); trap 'rm -rf "$root"' EXIT
n=0; fails=0
ok()  { n=$((n+1)); }
bad() { n=$((n+1)); fails=$((fails+1)); echo "FAIL: $*"; }

SSID_A=fictitious-ssid-AAAA; PASS_A=fictitious-pass-AAAA-1
SSID_B=fictitious-ssid-BBBB; PASS_B=fictitious-pass-BBBB-2
export E9P_LOCAL="$root/local.cfg"
write_local() { printf 'CONFIG_E9P_WIFI_SSID="%s"\nCONFIG_E9P_WIFI_PASSWORD="%s"\n' "$1" "$2" >"$E9P_LOCAL"; }
run_build() { "$here/build.sh" "$ver" --configure-only --root "$root/builds" "$@" >"$root/out" 2>&1; }
dir_of() { tail -1 "$root/out"; }
has() { grep -rqF -- "$1" "$2" 2>/dev/null; }          # does any file under $2 contain $1
leak() { # the build.sh output must never carry a fictitious value
    for v in "$SSID_A" "$PASS_A" "$SSID_B" "$PASS_B" overlay-ssid; do
        grep -qF -- "$v" "$root/out" && { bad "$1: build.sh printed a configuration value"; return; }
    done; ok
}

# 1. no credentials
rm -f "$E9P_LOCAL"
run_build && ok || bad "no credentials: $(tail -2 "$root/out")"
d1=$(dir_of); leak "none"
grep -q "credentials absent" "$root/out" && ok || bad "none: not reported as absent"
[ "$(stat -c %a "$d1")" = 700 ] && ok || bad "build dir mode"
! has "$SSID_A" "$d1" && ok || bad "none: a credential is in the new dir"

# 2. add A
write_local "$SSID_A" "$PASS_A"
run_build && ok || bad "add: $(tail -2 "$root/out")"
d2=$(dir_of); leak "add"
[ "$d2" != "$d1" ] && ok || bad "add: directory reused"
has "$SSID_A" "$d2/sdkconfig" && has "$PASS_A" "$d2/config/sdkconfig.h" && ok || bad "add: effective values missing"
! has "$SSID_A" "$d1" && ok || bad "add: the earlier directory changed"

# 3. change to B
write_local "$SSID_B" "$PASS_B"
run_build && ok || bad "change: $(tail -2 "$root/out")"
d3=$(dir_of); leak "change"
[ "$d3" != "$d2" ] && [ "$d3" != "$d1" ] && ok || bad "change: directory reused"
has "$SSID_B" "$d3/sdkconfig" && has "$PASS_B" "$d3/config/sdkconfig.h" && ok || bad "change: new values missing"
! has "$SSID_A" "$d3" && ! has "$PASS_A" "$d3" && ok || bad "change: old values leaked into the new dir"

# 4. removal
rm -f "$E9P_LOCAL"
run_build && ok || bad "remove: $(tail -2 "$root/out")"
d4=$(dir_of); leak "remove"
! has "$SSID_A" "$d4" && ! has "$SSID_B" "$d4" && ! has "$PASS_A" "$d4" && ! has "$PASS_B" "$d4" && ok || bad "remove: old credentials survive in the new dir"
grep -q "credentials absent" "$root/out" && ok || bad "remove: not reported as absent"

# 5. the original failure: reusing a directory with changed inputs must fail
#    loudly and leave the old sdkconfig as it was (it used to ignore the change)
idf_in() { (cd "$proj" && idf.py -B "$1" -DSDKCONFIG="$1/sdkconfig" -DSDKCONFIG_DEFAULTS="sdkconfig.defaults" \
            -DE9P_LOCAL_CONFIG="$E9P_LOCAL" -DIDF_TARGET=esp32s3 reconfigure) >"$root/idf" 2>&1; }
write_local "$SSID_B" "$PASS_B"
if idf_in "$d2"; then bad "reuse with changed credentials was accepted"; else
    grep -q "NEW build directory" "$root/idf" && ok || bad "reuse: wrong failure"
    has "$SSID_A" "$d2/sdkconfig" && ! has "$SSID_B" "$d2/sdkconfig" && ok || bad "reuse: sdkconfig was altered"
fi
rm -f "$E9P_LOCAL"
if idf_in "$d3"; then bad "reuse after removing the credentials was accepted"; else
    grep -q "NEW build directory" "$root/idf" && ok || bad "reuse after removal: wrong failure"
fi
# and legitimate reuse with identical inputs still works
write_local "$SSID_A" "$PASS_A"
idf_in "$d2" && ok || bad "reconfigure with unchanged inputs failed: $(tail -2 "$root/idf")"
! grep -qF -- "$PASS_A" "$root/idf" && ok || bad "idf.py printed a password"

# 5b. an sdkconfig of unknown origin (no input record) is refused, not trusted
mkdir -m 700 "$root/orphan"; cp "$d2/sdkconfig" "$root/orphan/sdkconfig"
if idf_in "$root/orphan"; then bad "an sdkconfig with no input record was accepted"; else
    grep -q "no input record" "$root/idf" && ok || bad "orphan: wrong failure: $(tail -1 "$root/idf")"
    ! grep -qF -- "$PASS_A" "$root/idf" && ok || bad "orphan: a password was printed"
fi

# 6. a value from another source than sdkconfig.local is caught, not shipped
printf 'CONFIG_E9P_WIFI_SSID="overlay-ssid"\n' >"$root/overlay"
rm -f "$E9P_LOCAL"
if run_build --overlay "$root/overlay"; then bad "an overlay SSID was accepted without credentials in the inputs"; else
    grep -q "MISMATCH" "$root/out" && ok || bad "mismatch: wrong failure: $(tail -1 "$root/out")"
    leak "mismatch"
fi

# 7. malformed credentials files are refused before any build
printf 'CONFIG_E9P_WIFI_SSID="a"\nCONFIG_E9P_WIFI_SSID="b"\n' >"$E9P_LOCAL"
run_build && bad "duplicate SSID accepted" || { grep -q "duplicated or has" "$root/out" && ok || bad "duplicate: wrong failure"; }
printf 'CONFIG_E9P_WIFI_PASSWORD="a\\\\b"\n' >"$E9P_LOCAL"
run_build && bad "backslash accepted" || { grep -q "duplicated or has" "$root/out" && ok || bad "backslash: wrong failure"; }

# 8. every new directory is distinct and private
[ "$(printf '%s\n' "$d1" "$d2" "$d3" "$d4" | sort -u | wc -l)" = 4 ] && ok || bad "directories not distinct"
[ "$(find "$root/builds" -mindepth 1 -maxdepth 1 ! -perm 700 | wc -l)" = 0 ] && ok || bad "a build dir is not mode 700"

echo "test_config ($ver): $((n-fails))/$n checks passed"
[ "$fails" -eq 0 ]
