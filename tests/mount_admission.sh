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
# SUDO and MOUNTINFO are test hooks, honoured only with E9P_TEST_STUBS=1.
. "$ROOT/tests/lib_mount_owner.sh"
. "$ROOT/tests/lib_msize.sh"
. "$ROOT/tests/lib_env.sh"
pass=0; fail=0; SPID=""; SREF=""; TD_DONE=0; TD_RC=0

say() { printf '%s\n' "$*"; [ -n "${OUT:-}" ] && [ -d "$OUT" ] && printf '%s\n' "$*" >> "$OUT/results.txt"; return 0; }
# ---- preconditions: no trap, nothing created, nothing registered
for m in "$M1" "$M2"; do
  mount_busy "$m"; rc=$?
  if [ "$rc" = 0 ]; then echo "ABORT: $m is already a mount point (or has mounts below it). Not ours: nothing touched."; exit 1
  elif [ "$rc" != 1 ]; then echo "ABORT: cannot read $MOUNTINFO: not assuming $m is free. Nothing touched."; exit 1; fi
  if [ "$STUB_MODE" = 0 ] && [ -d "$m" ] && [ -n "$(ls -A "$m" 2>/dev/null)" ]; then echo "ABORT: $m is not empty"; exit 1; fi
done
if ss -ltn | grep -q ":$PORT "; then echo "ABORT: port $PORT in use"; exit 1; fi
if [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ] && [ "${ALLOW_DIRTY:-0}" != 1 ]; then
  echo "ABORT: uncommitted changes (ALLOW_DIRTY=1 overrides and is recorded)"; exit 1; fi
OUT=${OUT:-$ROOT/build/mount-admission/$(date -u +%Y%m%dT%H%M%SZ)-$$}
mkdir -p "$(dirname "$OUT")" && mkdir "$OUT" || { echo "ABORT: $OUT exists"; exit 1; }
: > "$OUT/results.txt"
BIN=$OUT/bin/e9p_synth_server
if [ "$STUB_MODE" = 1 ] && [ -n "${E9P_STUB_PREBUILT:-}" ]; then   # tests only: skip the compile
  mkdir -p "$OUT/bin" && cp "$E9P_STUB_PREBUILT/e9p_synth_server" "$OUT/bin/" || { echo "ABORT: cannot copy the prebuilt test binary"; exit 1; }
else
  make -C "$ROOT" BUILD="$OUT/bin" CFLAGS="-O2 -g" server >"$OUT/build.log" 2>&1 || { echo "ABORT: build failed ($OUT/build.log)"; exit 1; }
fi
SERVER_SHA=$(sha256_file "$BIN") || { echo "ABORT: cannot compute a valid sha256 of $BIN"; exit 1; }
LOG=$OUT/server.log
ok()  { pass=$((pass+1)); say "PASS  $1"; }
bad() { fail=$((fail+1)); say "FAIL  $1${2:+  [$2]}"; }
eq()  { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1" "got '$2' want '$3'"; fi; }

teardown() {
  [ "$TD_DONE" = 1 ] && return "$TD_RC"
  TD_DONE=1
  local rc=0
  [ -n "$SREF" ] && child_alive "$SREF" && kill -CONT "$SPID" 2>/dev/null
  reap_tracked 3 || rc=1
  cleanup_mounts || rc=1
  if [ -n "$SREF" ]; then
    reap_child "$SREF" 3 || rc=1
    collect_child "$SPID"
  fi
  release_dirs || rc=1
  TD_RC=$rc
  return "$rc"
}
on_exit() { local rc=$?
            teardown || { say "FAIL  cleanup left residue (see RESIDUE lines above); preserve the evidence and stop"
                          [ "$rc" = 0 ] && exit 1; }; }
trap on_exit EXIT
trap 'exit 130' INT TERM
finish() {
  teardown || bad "cleanup" "residue left behind; see RESIDUE lines"
  say; say "RESULT: $pass passed, $fail failed"
  [ "$fail" -eq 0 ]
  exit $?
}

say "== environment"
record_env
say "output: $OUT"
say "binary: server=$SERVER_SHA (digest taken right after the build)"
[ "$STUB_MODE" = 1 ] && say "WARN  STUB MODE: sudo and mountinfo are test doubles (E9P_TEST_STUBS=1). This is not a real run."
$SUDO modprobe 9pnet_fd || { say "ABORT: cannot load 9pnet_fd"; exit 1; }
$SUDO modprobe 9p || { say "ABORT: cannot load 9p"; exit 1; }
for m in "$M1" "$M2"; do acquire_dir "$m" || exit 1; done
SARGS="--msize 4096 --conns 1 --waiting 1 --grace-ms $GRACE_MS -v"
say "server: $BIN --port $PORT $SARGS"
"$BIN" --port "$PORT" $SARGS 2> "$LOG" &
SPID=$!; child_register SREF "$SPID" || { say "ABORT: server did not start"; exit 1; }
for _ in $(seq 50); do ss -ltnpH "sport = :$PORT" 2>/dev/null | grep -q "pid=$SPID," && break; sleep 0.1; done
ss -ltnpH "sport = :$PORT" 2>/dev/null | grep -q "pid=$SPID," || { say "ABORT: the server this script started is not the listener on $PORT"; exit 1; }

O="trans=tcp,port=$PORT,version=9p2000,cache=none,msize=4096"
acquire_mount "$M1" "$SUDO" timeout -k 2 30 mount -t 9p 127.0.0.1 "$M1" -o "$O" || { say "ABORT: first mount failed"; exit 1; }
eq "first mount reads" "$(timeout -k 2 10 cat "$M1/version")" "embedded-9p synth 0"
OPTS1=$(mnt_options "$M1")
say "effective mount options: $OPTS1"
msize_collect "$LOG" "x x 9p $OPTS1" 4096
say "INFO  $M_DESC"
EXPECT_NEGOTIATED=4096
if [ "$STUB_MODE" = 1 ]; then say "INFO  stub mode: no kernel client sends a Tversion, msize cross-check not applicable"
elif msize_check; then ok "msize values known and consistent"; else bad "msize values" "$MSIZE_WHY"; fi

# ---- the second mount: must be refused by the server's grace expiry
L0=$(wc -l < "$LOG"); EV0=$(grep -cE '^\[[0-9.]+\] (admit|close) ' "$LOG")
second_mount() { "$SUDO" timeout -k 2 30 mount -t 9p 127.0.0.1 "$M2" -o "$O" 2> "$OUT/second.err"; SECOND_RC=$?; return "$SECOND_RC"; }
t0=$(mono_ms)
acquire_mount "$M2" second_mount; ARC=$?
t1=$(mono_ms); EL=$((t1 - t0))
say "second mount: acquire=$ARC mount rc=${SECOND_RC:-none} after $EL ms: $(tr '\n' ' ' < "$OUT/second.err")"
[ "$ARC" = 1 ] && ok "the second mount was not established" || bad "the second mount was not established" "acquire rc=$ARC (0 = it mounted, 2 = ambiguity)"
eq "mount exited with 'mount failure' (32), not a timeout (124), sudo/local error or success" "${SECOND_RC:-none}" "32"
eq "no second mount exists" "$(mi_count "$M2")" "0"
NEWLOG=$(tail -n +$((L0 + 1)) "$LOG")
eq "server refused exactly one connection for grace expiry" "$(printf '%s\n' "$NEWLOG" | grep -c 'refuse .*(grace period expired)')" "1"
eq "no other refusal reason" "$(printf '%s\n' "$NEWLOG" | grep -c 'refuse ')" "1"
if [ "$EL" -ge $((GRACE_MS - 200)) ] && [ "$EL" -le $((GRACE_MS + 3000)) ]; then ok "refusal after the grace period ($EL ms, grace $GRACE_MS ms)"
else bad "refusal timing" "$EL ms for a $GRACE_MS ms grace"; fi
eq "first mount still works" "$(timeout -k 2 10 cat "$M1/version")" "embedded-9p synth 0"
# connection accounting AFTER the last read: the whole interval counts
eq "the first session saw no admit/close from the refusal to the final read" "$(grep -cE '^\[[0-9.]+\] (admit|close) ' "$LOG")" "$EV0"
finish
