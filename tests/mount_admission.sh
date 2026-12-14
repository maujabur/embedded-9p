#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Admission policy against the real Linux client (docs/transport.md section 3).
# With --conns 1 a second mount opens a second TCP connection. REJECT_NEW +
# grace must keep the first mount working and refuse the second one after the
# grace period, and the refusal must come from THE SERVER's grace expiry: not
# from a timeout, a sudo/local failure or an immediate rejection.
#
# Needs sudo for modprobe, mkdir/rmdir (only if absent), mount and umount. Uses
# a second mount point. Ownership rules: tests/lib_mount_owner.sh (nothing that
# existed before the run is ever unmounted, signalled or removed).
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PORT=${PORT:-5640}
M1=${M1:-/mnt/e9p}
M2=${M2:-/mnt/e9p2}
GRACE_MS=3000
SUDO=${SUDO:-sudo}
MOUNTINFO=${MOUNTINFO:-/proc/self/mountinfo}
. "$ROOT/tests/lib_mount_owner.sh"
. "$ROOT/tests/lib_msize.sh"
. "$ROOT/tests/lib_env.sh"
pass=0; fail=0; SPID=""; SREF=""; CREATED=()

say() { printf '%s\n' "$*"; [ -n "${OUT:-}" ] && [ -d "$OUT" ] && printf '%s\n' "$*" >> "$OUT/results.txt"; return 0; }
# ---- preconditions: no trap, nothing created, nothing registered
for m in "$M1" "$M2"; do
  if mount_busy "$m"; then echo "ABORT: $m is already a mount point (or has mounts below it). Not ours: nothing touched."; exit 1; fi
  if [ -d "$m" ] && [ -n "$(ls -A "$m" 2>/dev/null)" ]; then echo "ABORT: $m is not empty"; exit 1; fi
done
if ss -ltn | grep -q ":$PORT "; then echo "ABORT: port $PORT in use"; exit 1; fi
if [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ] && [ "${ALLOW_DIRTY:-0}" != 1 ]; then
  echo "ABORT: uncommitted changes (ALLOW_DIRTY=1 overrides and is recorded)"; exit 1; fi
OUT=${OUT:-$ROOT/build/mount-admission/$(date -u +%Y%m%dT%H%M%SZ)-$$}
mkdir -p "$(dirname "$OUT")" && mkdir "$OUT" || { echo "ABORT: $OUT exists"; exit 1; }
: > "$OUT/results.txt"
BIN=$OUT/bin/e9p_synth_server
make -C "$ROOT" BUILD="$OUT/bin" CFLAGS="-O2 -g" server >"$OUT/build.log" 2>&1 || { echo "ABORT: build failed ($OUT/build.log)"; exit 1; }
LOG=$OUT/server.log
ok()  { pass=$((pass+1)); say "PASS  $1"; }
bad() { fail=$((fail+1)); say "FAIL  $1${2:+  [$2]}"; }
eq()  { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1" "got '$2' want '$3'"; fi; }
now_ms() { date +%s%3N; }

cleanup() {
  [ -n "$SREF" ] && child_alive "$SREF" && kill -CONT "$SPID" 2>/dev/null
  cleanup_mounts
  reap_child "$SREF" 3; wait "$SPID" 2>/dev/null
  for m in "${CREATED[@]:-}"; do [ -n "$m" ] && ! mount_busy "$m" && $SUDO rmdir "$m" 2>/dev/null; done
}
trap cleanup EXIT
trap 'exit 130' INT TERM

say "== environment"
record_env
say "output: $OUT"
say "binary: $(sha256sum "$BIN" | sed "s|$OUT/bin/||")"
$SUDO modprobe 9pnet_fd || { say "ABORT: cannot load 9pnet_fd"; exit 1; }
$SUDO modprobe 9p || { say "ABORT: cannot load 9p"; exit 1; }
for m in "$M1" "$M2"; do
  [ -d "$m" ] || { $SUDO mkdir "$m" && CREATED+=("$m") || { say "ABORT: cannot create $m"; exit 1; }; }
done
SARGS="--msize 4096 --conns 1 --waiting 1 --grace-ms $GRACE_MS -v"
say "server: $BIN --port $PORT $SARGS"
"$BIN" --port "$PORT" $SARGS 2> "$LOG" &
SPID=$!; child_register SREF "$SPID" || { say "ABORT: server did not start"; exit 1; }
for _ in $(seq 50); do ss -ltnpH "sport = :$PORT" 2>/dev/null | grep -q "pid=$SPID," && break; sleep 0.1; done
ss -ltnpH "sport = :$PORT" 2>/dev/null | grep -q "pid=$SPID," || { say "ABORT: the server this script started is not the listener on $PORT"; exit 1; }

O="trans=tcp,port=$PORT,version=9p2000,cache=none,msize=4096"
acquire_mount "$M1" $SUDO timeout -k 2 30 mount -t 9p 127.0.0.1 "$M1" -o "$O" || { say "ABORT: first mount failed"; exit 1; }
eq "first mount reads" "$(timeout -k 2 10 cat "$M1/version")" "embedded-9p synth 0"
say "effective mount line: $(grep " $M1 9p " /proc/mounts)"
msize_collect "$LOG" "$(grep " $M1 9p " /proc/mounts)" 4096
say "INFO  $M_DESC"
EXPECT_NEGOTIATED=4096
if msize_check; then ok "msize values known and consistent"; else bad "msize values" "$MSIZE_WHY"; fi

# ---- the second mount: must be refused by the server's grace expiry
L0=$(wc -l < "$LOG"); EV0=$(grep -cE '^\[[0-9.]+\] (admit|close) ' "$LOG")
second_mount() { $SUDO timeout -k 2 30 mount -t 9p 127.0.0.1 "$M2" -o "$O" 2> "$OUT/second.err"; SECOND_RC=$?; return "$SECOND_RC"; }
t0=$(now_ms)
acquire_mount "$M2" second_mount; ARC=$?
t1=$(now_ms); EL=$((t1 - t0))
say "second mount: acquire=$ARC mount rc=${SECOND_RC:-none} after $EL ms: $(tr '\n' ' ' < "$OUT/second.err")"
[ "$ARC" = 1 ] && ok "the second mount was not established" || bad "the second mount was not established" "acquire rc=$ARC (0 = it mounted, 2 = ambiguity)"
eq "mount exited with 'mount failure' (32), not a timeout (124), sudo/local error or success" "${SECOND_RC:-none}" "32"
eq "no second mount exists" "$(mi_entries "$M2" | wc -l)" "0"
NEWLOG=$(tail -n +$((L0 + 1)) "$LOG")
eq "server refused exactly one connection for grace expiry" "$(printf '%s\n' "$NEWLOG" | grep -c 'refuse .*(grace period expired)')" "1"
eq "no other refusal reason" "$(printf '%s\n' "$NEWLOG" | grep -c 'refuse ')" "1"
if [ "$EL" -ge $((GRACE_MS - 200)) ] && [ "$EL" -le $((GRACE_MS + 3000)) ]; then ok "refusal after the grace period ($EL ms, grace $GRACE_MS ms)"
else bad "refusal timing" "$EL ms for a $GRACE_MS ms grace"; fi
eq "the first session saw no admit/close meanwhile" "$(grep -cE '^\[[0-9.]+\] (admit|close) ' "$LOG")" "$EV0"
eq "first mount still works" "$(timeout -k 2 10 cat "$M1/version")" "embedded-9p synth 0"
say; say "RESULT: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
