#!/bin/bash
# Tests for freeze.sh and flash.sh with a FAKE build and a FAKE esptool.
# No SDK, no board, no serial port, no network. Run: tools/test_tools.sh
set -u
umask 077
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
t=$(mktemp -d); trap 'chmod -R u+rwx "$t" 2>/dev/null; rm -rf "$t"' EXIT
fails=0; n=0
ok()   { n=$((n+1)); }
bad()  { n=$((n+1)); fails=$((fails+1)); echo "FAIL: $*"; }
expect_ok()   { local d=$1; shift; if "$@" >"$t/out" 2>&1; then ok; else bad "$d (rc!=0): $(tail -2 "$t/out")"; fi; }
expect_fail() { local d=$1 pat=$2; shift 2; if "$@" >"$t/out" 2>&1; then bad "$d: succeeded"; elif grep -q -- "$pat" "$t/out"; then ok; else bad "$d: wrong reason: $(tail -1 "$t/out")"; fi; }

export E9P_IDF_VERSION=v5.5.6 E9P_ESPTOOL_VERSION=4.14.0 E9P_TOOLCHAIN=fake-gcc
SERIAL=68:EE:8F:DA:A8:58

mkbuild() { # dir style
    local b=$1 style=${2:-underscore}
    mkdir -p "$b/bootloader" "$b/partition_table"
    head -c 20464 /dev/urandom >"$b/bootloader/bootloader.bin"
    head -c 3072 /dev/urandom >"$b/partition_table/partition-table.bin"
    head -c 100000 /dev/urandom >"$b/e9p_esp32.bin"
    if [ "$style" = underscore ]; then
        printf -- '--flash_mode dio --flash_freq 80m --flash_size 4MB\n0x0 bootloader/bootloader.bin\n0x10000 e9p_esp32.bin\n0x8000 partition_table/partition-table.bin\n' >"$b/flash_args"
    else
        printf -- '--flash-mode dio --flash-freq 80m --flash-size 4MB\n0x0 bootloader/bootloader.bin\n0x8000 partition_table/partition-table.bin\n0x10000 e9p_esp32.bin\n' >"$b/flash_args"
    fi
    echo abcdef >"$b/e9p_inputs.sha256"
}

# fake esptool: records its argv, answers "version"
cat >"$t/esptool" <<'EOS'
#!/bin/bash
[ "${1:-}" = version ] && { echo "esptool.py v4.14.0"; exit 0; }
printf '%s\n' "$*" >>"$FAKE_LOG"
EOS
chmod +x "$t/esptool"
export E9P_ESPTOOL="$t/esptool" FAKE_LOG="$t/calls"

mkbuild "$t/b1"
expect_ok "freeze" "$here/freeze.sh" "$t/b1" --credentials present --sdk 5.5.6
tok=$(grep 'authorization token' "$t/out" | sed 's/.*: //')
m="$t/b1/frozen/manifest.txt"
[ "$tok" = "$(sha256sum "$m" | cut -d' ' -f1)" ] && ok || bad "token is not the manifest hash"
[ "$(stat -c %a "$m")" = 400 ] && [ "$(stat -c %a "$t/b1/frozen/app.bin")" = 400 ] && [ "$(stat -c %a "$t/b1/frozen")" = 500 ] && ok || bad "frozen permissions"
grep -q '^credentials=present$' "$m" && grep -q '^flash_mode=dio$' "$m" && grep -q '^flash_size=4MB$' "$m" && grep -q '^esptool_style=underscore$' "$m" && ok || bad "manifest fields"
[ "$(grep -c '^file=' "$m")" = 3 ] && ok || bad "manifest file lines"
expect_fail "freeze twice" "already exists" "$here/freeze.sh" "$t/b1"
# the 6.0.2 spelling is normalised to the same manifest layout
mkbuild "$t/b2" hyphen
E9P_IDF_VERSION=v6.0.2 E9P_ESPTOOL_VERSION=5.1.0 expect_ok "freeze hyphen" "$here/freeze.sh" "$t/b2" --credentials absent --sdk 6.0.2
grep -q '^esptool_style=hyphen$' "$t/b2/frozen/manifest.txt" && grep -q '^flash_freq=80m$' "$t/b2/frozen/manifest.txt" && ok || bad "hyphen manifest"
# an unexpected image set is refused
mkbuild "$t/b3"; echo "0x20000 extra.bin" >>"$t/b3/flash_args"
expect_fail "extra image" "exactly 3" "$here/freeze.sh" "$t/b3"
mkbuild "$t/b4"; sed -i 's/0x10000 e9p_esp32.bin/0x20000 e9p_esp32.bin/' "$t/b4/flash_args"
expect_fail "moved app" "unexpected image" "$here/freeze.sh" "$t/b4"
# missing versions are refused rather than recorded as empty
mkbuild "$t/b5"
mkdir "$t/fakebin"; printf '#!/bin/sh\nexit 1\n' >"$t/fakebin/python"; chmod +x "$t/fakebin/python"
expect_fail "unknown esptool" "cannot determine" env E9P_ESPTOOL_VERSION= PATH="$t/fakebin:$PATH" "$here/freeze.sh" "$t/b5"

# ---- flash.sh ---------------------------------------------------------------
mkdir "$t/byid"; ln -s /dev/full "$t/byid/usb-Espressif_USB_JTAG_serial_debug_unit_${SERIAL}-if00"
export E9P_BY_ID_DIR="$t/byid"
port="$t/byid/usb-Espressif_USB_JTAG_serial_debug_unit_${SERIAL}-if00"
F=("$here/flash.sh" --manifest "$m" --authorize "$tok" --port "$port" --expect-serial "$SERIAL")

: >"$t/calls"
expect_ok "dry run" "${F[@]}"
grep -q "dry run: nothing was touched" "$t/out" && ok || bad "dry run message"
[ ! -s "$t/calls" ] && ok || bad "dry run called esptool"
grep -q -- "write_flash --flash_mode dio --flash_freq 80m --flash_size 4MB 0x0 .*bootloader.bin 0x8000 .*partition-table.bin 0x10000 .*app.bin" "$t/out" && ok || bad "dry run command"
! grep -q "erase" "$t/out" && ok || bad "an erase appeared"
! grep -q "idf.py" "$t/out" && ok || bad "idf.py appeared"

expect_fail "wrong token" "does not match the authorization" "$here/flash.sh" --manifest "$m" --authorize 00 --port "$port" --expect-serial "$SERIAL"
expect_fail "wrong serial" "does not contain the expected serial" "$here/flash.sh" --manifest "$m" --authorize "$tok" --port "$port" --expect-serial 11:22:33:44:55:66
expect_fail "ttyACM name" "must be a" "$here/flash.sh" --manifest "$m" --authorize "$tok" --port /dev/ttyACM0 --expect-serial "$SERIAL"
expect_fail "esptool version" "differs from the manifest" env E9P_ESPTOOL_VERSION=5.0.0 "${F[@]}"

# tamper with a copy of the frozen directory: image, size, manifest
cp -r "$t/b1/frozen" "$t/c1"; chmod -R u+rwx "$t/c1"
printf 'X' | dd of="$t/c1/app.bin" bs=1 seek=500 conv=notrunc 2>/dev/null
expect_fail "flipped byte" "SHA-256 of app.bin differs" "$here/flash.sh" --manifest "$t/c1/manifest.txt" --authorize "$tok" --port "$port" --expect-serial "$SERIAL"
cp -r "$t/b1/frozen" "$t/c2"; chmod -R u+rwx "$t/c2"; echo 0 >>"$t/c2/bootloader.bin"
expect_fail "longer image" "size of bootloader.bin" "$here/flash.sh" --manifest "$t/c2/manifest.txt" --authorize "$tok" --port "$port" --expect-serial "$SERIAL"
cp -r "$t/b1/frozen" "$t/c3"; chmod -R u+rwx "$t/c3"; sed -i 's/flash_mode=dio/flash_mode=qio/' "$t/c3/manifest.txt"
expect_fail "edited argument" "does not match the authorization" "$here/flash.sh" --manifest "$t/c3/manifest.txt" --authorize "$tok" --port "$port" --expect-serial "$SERIAL"
cp -r "$t/b1/frozen" "$t/c4"; chmod -R u+rwx "$t/c4"; rm "$t/c4/partition-table.bin"; ln -s "$t/c4/app.bin" "$t/c4/partition-table.bin"
expect_fail "symlinked image" "missing or not a regular file" "$here/flash.sh" --manifest "$t/c4/manifest.txt" --authorize "$tok" --port "$port" --expect-serial "$SERIAL"
# a re-authorised, re-hashed manifest with an unknown key is refused
cp -r "$t/b1/frozen" "$t/c5"; chmod -R u+rwx "$t/c5"; echo "extra=1" >>"$t/c5/manifest.txt"
tok5=$(sha256sum "$t/c5/manifest.txt" | cut -d' ' -f1)
expect_fail "unknown key" "unknown keys" "$here/flash.sh" --manifest "$t/c5/manifest.txt" --authorize "$tok5" --port "$port" --expect-serial "$SERIAL"


# ---- the three address/file pairs must be exact and unique (M003-C) -----------
variant() { # name sed-expr  -> $vm manifest, $vt token, prepared in $t/v-name
    local d="$t/v-$1"; cp -r "$t/b1/frozen" "$d"; chmod -R u+rwx "$d"
    sed -i "$2" "$d/manifest.txt"; vm="$d/manifest.txt"; vt=$(sha256sum "$vm" | cut -d' ' -f1)
}
vflash() { "$here/flash.sh" --manifest "$vm" --authorize "$vt" --port "$port" --expect-serial "$SERIAL"; }
approw=$(grep '^file=0x10000 ' "$t/b1/frozen/manifest.txt")
variant dup "s|^file=0x8000 partition-table.bin.*|$approw|"
expect_fail "app listed twice (3 lines)" "appears twice" vflash
variant swap 's|^file=0x8000 partition|file=0x10000 partition|; s|^file=0x10000 app.bin|file=0x8000 app.bin|'
expect_fail "swapped addresses" "does not belong at address" vflash
variant upper 's|^file=0x8000 |file=0X8000 |'
expect_fail "0X8000" "malformed or unexpected file entry" vflash
variant zero 's|^file=0x8000 |file=0x08000 |'
expect_fail "0x08000" "malformed or unexpected file entry" vflash
variant two 's|^file=0x0 bootloader.bin|file=0x0 app.bin|'
expect_fail "app at two addresses" "does not belong\|appears twice" vflash
variant extra '$a'"$approw"
expect_fail "fourth pair" "exactly 3" vflash
variant missing 's|^file=0x0 bootloader.bin|file=0x0 bootloader.bin|; s|^file=0x8000 partition-table.bin|file=0x0 bootloader.bin|'
expect_fail "bootloader twice, no partition table" "appears twice" vflash
variant path 's|^file=0x10000 app.bin|file=0x10000 ../app.bin|'
expect_fail "path in the name" "malformed or unexpected file entry" vflash
variant hash 's|^\(file=0x10000 app.bin [0-9]* \)\(.*\)$|\1\U\2|'
expect_fail "uppercase hash" "malformed or unexpected file entry" vflash
variant space 's|^file=0x10000 app.bin|file=0x10000  app.bin|'
expect_fail "double space" "malformed or unexpected file entry" vflash
# a manifest listing the same three pairs in another ORDER is fine, and the
# command is canonical (ascending addresses) either way
variant order '/^file=0x0 /{h;d};/^file=0x10000 /{G}'
vflash >"$t/out" 2>&1 && ok || bad "reordered manifest refused: $(tail -1 "$t/out")"
grep -q "0x0 .*bootloader.bin 0x8000 .*partition-table.bin 0x10000 .*app.bin" "$t/out" && ok || bad "command not canonical for a reordered manifest"

# execute with the fake tool: exactly two calls, in order, no rebuild, no erase
: >"$t/calls"
expect_ok "execute" "${F[@]}" --execute
[ "$(wc -l <"$t/calls")" = 2 ] && ok || bad "expected 2 esptool calls, got $(wc -l <"$t/calls")"
sed -n 1p "$t/calls" | grep -q -- "--chip esp32s3 -p $port -b 460800 --before default_reset --after hard_reset write_flash" && ok || bad "write call"
sed -n 2p "$t/calls" | grep -q -- "verify_flash 0x0 .*bootloader.bin 0x8000 .*partition-table.bin 0x10000 .*app.bin" && ok || bad "verify call"
! grep -q "erase" "$t/calls" && ok || bad "erase in execute"
# the port is held by another process: refused
( exec 7</dev/full; exec sleep 60 ) & holder=$!   # exec: $! is the holder itself, so kill releases the fd
sleep 0.5; : >"$t/calls"
expect_fail "port busy" "holds" "${F[@]}" --execute
[ ! -s "$t/calls" ] && ok || bad "busy port was still used"
kill $holder 2>/dev/null; wait $holder 2>/dev/null
# hyphen manifest (6.0.2 esptool): spelling and --after names
m2="$t/b2/frozen/manifest.txt"; tok2=$(sha256sum "$m2" | cut -d' ' -f1)
: >"$t/calls"
E9P_ESPTOOL_VERSION=5.1.0 "$here/flash.sh" --manifest "$m2" --authorize "$tok2" --port "$port" --expect-serial "$SERIAL" --execute >"$t/out" 2>&1 && ok || bad "hyphen execute: $(tail -1 "$t/out")"
sed -n 1p "$t/calls" | grep -q -- "--before default-reset --after hard-reset write-flash --flash-mode dio --flash-freq 80m --flash-size 4MB" && ok || bad "hyphen spelling"
# non-device by-id target
ln -sf /etc/hostname "$t/byid/usb-x_${SERIAL}-if00"
expect_fail "not a device" "not a character device" "$here/flash.sh" --manifest "$m" --authorize "$tok" --port "$t/byid/usb-x_${SERIAL}-if00" --expect-serial "$SERIAL" --execute

# nothing printed a secret-looking value: manifests carry only presence flags
! grep -qi 'ssid=\|password=' "$m" "$t/b2/frozen/manifest.txt" && ok || bad "manifest has credential keys"

# clean.sh removes a frozen build directory, and only such a directory
mkdir "$t/root"; bd="$t/root/5.5.6-20261215T000000Z-1-2"; mkbuild "$bd"
"$here/freeze.sh" "$bd" >/dev/null 2>&1
expect_ok "clean frozen build" "$here/clean.sh" "$bd"
[ ! -e "$bd" ] && ok || bad "build directory still exists"
mkdir "$t/root/other"; touch "$t/root/other/e9p_inputs.sha256"
expect_fail "clean wrong name" "not a build.sh directory name" "$here/clean.sh" "$t/root/other"
mkdir "$t/root/5.5.6-20261215T000000Z-3-4"
expect_fail "clean no record" "no input record" "$here/clean.sh" "$t/root/5.5.6-20261215T000000Z-3-4"

echo "test_tools: $((n-fails))/$n checks passed"
[ "$fails" -eq 0 ]
