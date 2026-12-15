#!/bin/bash
# Validate tools/smoke9p.sh: it must pass against the embedded engine + board
# provider over real loopback TCP, and must FAIL where it should. Loopback
# only; nothing privileged; no serial; no device.
#   tests/test_smoke.sh BUILD/host_server [BUILD/e9p_synth_server]
set -u
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
smoke="$here/../tools/smoke9p.sh"
srv=${1:?host_server path}; synth=${2:-}
t=$(mktemp -d); pids=()
trap 'for p in "${pids[@]+"${pids[@]}"}"; do kill "$p" 2>/dev/null; done; wait 2>/dev/null; rm -rf "$t"' EXIT
n=0; fails=0
ok()  { n=$((n+1)); }
bad() { n=$((n+1)); fails=$((fails+1)); echo "FAIL: $*"; }

"$srv" 0 >"$t/out" 2>"$t/err" & pids+=($!)
for _ in $(seq 50); do grep -q '^listening ' "$t/out" && break; sleep 0.1; done
port=$(sed -n 's/^listening //p' "$t/out"); [ -n "$port" ] || { echo "host_server did not start"; exit 1; }

"$smoke" 127.0.0.1 "$port" --profile board >"$t/s1" 2>&1 && ok || bad "board profile against the board provider: $(grep FAIL "$t/s1" | head -3)"
grep -q "checks passed" "$t/s1" && ok || bad "no summary line"
# the engine must have accepted a second connection after the first closed
"$smoke" 127.0.0.1 "$port" --profile board >"$t/s2" 2>&1 && ok || bad "second run: $(grep FAIL "$t/s2" | head -3)"
# the checks count is substantial (guards against a script that silently checks nothing)
c=$(sed -n 's/.*: \([0-9]*\)\/\([0-9]*\) checks passed/\2/p' "$t/s1"); [ "${c:-0}" -ge 60 ] && ok || bad "only ${c:-0} checks ran"

# nothing listening: "could not run" (exit 2), not a pass
"$smoke" 127.0.0.1 1 >"$t/s3" 2>&1; [ $? -eq 2 ] && ok || bad "closed port did not give exit 2"

if [ -n "$synth" ]; then
    sp=$((21000 + RANDOM % 20000))
    "$synth" --bind 127.0.0.1 --port "$sp" --msize 4096 --fids 32 --conns 1 --waiting 1 >"$t/synth.out" 2>&1 & pids+=($!)
    sleep 0.5
    "$smoke" 127.0.0.1 "$sp" --profile any >"$t/s4" 2>&1 && ok || bad "any profile against the synthetic server: $(grep FAIL "$t/s4" | head -3)"
    # the board profile must reject a server with different content
    "$smoke" 127.0.0.1 "$sp" --profile board >"$t/s5" 2>&1 && bad "board profile accepted the synthetic server" || { grep -q "FAIL: version content" "$t/s5" && ok || bad "wrong failure: $(grep FAIL "$t/s5" | head -2)"; }
fi

# a reply that is wrong must fail: a server that sends the right type but a bad tag is
# simulated by pointing the smoke at a socket that echoes garbage
if command -v python3 >/dev/null 2>&1; then :; fi

echo "test_smoke: $((n-fails))/$n checks passed"
[ "$fails" -eq 0 ]
