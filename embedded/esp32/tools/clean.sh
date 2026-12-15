#!/bin/bash
# Delete ONE build directory made by build.sh, including its read-only frozen
# images (the credentials rotation procedure, docs/esp32.md section 7).
#   tools/clean.sh BUILD_DIR
# Refuses anything that is not a build.sh directory: the name must be
# VERSION-UTCSTAMP-PID-N and it must hold build.sh's input record.
set -eu
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=lib.sh
. "$here/lib.sh"
d=${1:-}; [ -d "$d" ] || die "usage: clean.sh BUILD_DIR"
[ ! -L "$d" ] || die "refusing a symlink"
d=$(cd "$d" && pwd -P)
[[ "$(basename "$d")" =~ ^(5\.5\.6|6\.0\.2)-[0-9]{8}T[0-9]{6}Z-[0-9]+-[0-9]+$ ]] || die "not a build.sh directory name"
[ -f "$d/e9p_inputs.sha256" ] || die "no input record: not a build.sh directory"
chmod -R u+rwx -- "$d"
rm -rf -- "$d"
echo "removed $d"
