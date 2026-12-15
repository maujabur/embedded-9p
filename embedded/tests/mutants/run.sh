#!/bin/bash
# Mutation check: every *.patch in this directory is a small deliberate bug.
# Each is applied to a COPY of the tree and the suite named in its header must
# FAIL ("killed"). A mutant that survives means a test is missing or too weak.
# No dependency beyond bash, git (for `git apply`), make and a C compiler.
#
#   embedded/tests/mutants/run.sh [--only SUBSTRING]
#
# Patch header (lines before the diff, ignored by git apply):
#   # mutant: what is broken
#   # test:   net | board | smoke | tools | config
# `config` needs the ESP-IDF 5.5.6 or 6.0.2 environment already active (it runs
# tools/test_config.sh); without it the mutant is reported SKIPPED.
# Exit 0 only if no mutant survived or failed to apply.
set -u
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
repo=$(cd "$here/../../.." && pwd)
only=; [ "${1:-}" = --only ] && only=${2:-}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
killed=0; survived=0; skipped=0; broken=0

for p in "$here"/*.patch; do
    name=$(basename "$p" .patch)
    [ -z "$only" ] || [[ "$name" == *"$only"* ]] || continue
    what=$(sed -n 's/^# mutant: //p' "$p" | head -1)
    suite=$(sed -n 's/^# test: *//p' "$p" | head -1)
    rm -rf "$tmp/t"; mkdir "$tmp/t"
    ( cd "$repo" && tar cf - --exclude='./embedded/build' --exclude='./embedded/esp32/build*' \
        --exclude='./embedded/esp32/builds' --exclude=.git include src examples Makefile embedded ) | tar xf - -C "$tmp/t"
    if ! ( cd "$tmp/t" && git apply --whitespace=nowarn "$p" ) 2>"$tmp/err"; then
        echo "BROKEN   $name: does not apply ($(head -1 "$tmp/err"))"; broken=$((broken+1)); continue
    fi
    case "$suite" in
        net)   cmd="make -s -C embedded check-net" ;;
        board) cmd="make -s -C embedded check-board" ;;
        smoke) cmd="make -s -C embedded check-smoke" ;;
        tools) cmd="embedded/esp32/tools/test_tools.sh" ;;
        config)
            if ! command -v idf.py >/dev/null; then echo "SKIPPED  $name: needs an active ESP-IDF"; skipped=$((skipped+1)); continue; fi
            v=$(idf.py --version | grep -o '[0-9][0-9.]*' | head -1)
            cmd="embedded/esp32/tools/test_config.sh $v" ;;
        *) echo "BROKEN   $name: unknown suite '$suite'"; broken=$((broken+1)); continue ;;
    esac
    if ( cd "$tmp/t" && eval "$cmd" ) >"$tmp/log" 2>&1; then
        echo "SURVIVED $name: $what"; survived=$((survived+1))
    else
        echo "killed   $name"; killed=$((killed+1))
    fi
done
echo "mutants: $killed killed, $survived survived, $skipped skipped, $broken broken"
[ "$survived" -eq 0 ] && [ "$broken" -eq 0 ]
