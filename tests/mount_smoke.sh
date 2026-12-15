#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Linux v9fs mount validation of the synthetic server (issue #2).
#
# This is the test that counts: it mounts the server with the kernel 9p
# client and drives it through ordinary tools. It needs root for modprobe,
# mount and umount only (the script calls sudo for those three). See
# docs/linux-mount.md.
#
#   tests/mount_smoke.sh [-o EXTRA_MOUNT_OPTS] [-p functional|recovery|length|m002|wdiag]
#
# Phases: "functional" (default) is the ordinary test list; "recovery" kills,
# stops and restarts the server under a live mount and times what happens;
# "length" checks reported sizes against append, truncate, tail, tail -f, cp.
# Add --no-length to SERVER_ARGS to run the same phase against a provider
# without the length callback (the pre-P1 behaviour); results are then only
# recorded, not judged.
#
# Phase "wdiag" (M002-G) is a minimal diagnostic run for the six write failures
# seen in the first Linux validation: it only separates an immediate error from
# a deferred one (write, fstat, optional fsync, close, each recorded apart). It
# asks for NO privilege beyond the functional phase's (no root probes) and keeps
# every criterion: a zero-byte return is not a refusal. docs/linux-write-diagnosis.md.
# Its parameters are the historical ones of M002-F A and are enforced, not
# defaulted: MSIZE=8192, EXPECT_NEGOTIATED=4096, SERVER_ARGS="--msize 4096 --conns
# 1 --waiting 1", no -o. A divergence stops the run before any diagnostic write.
#
# Phase "m002" is the post-M001/M002 validation list (setup window, established
# idle, M001-R cases, invalid names); see docs/linux-mount-m002.md. Run it with
# SERVER_ARGS containing --setup-ms 3000 so that the window is short.
#
# Negative tests (expect_errno) pass only for the INTENDED errno, with server
# evidence, a surviving session and unchanged state: a timeout, a disconnect or
# a local failure can no longer pass as "expected denial" (audit C10). The
# oracle is unit-tested without privileges by tests/test_errno_oracle.sh.
#
# Environment: PORT (default 5640), MNT (default /mnt/e9p), OUT (log dir).
# Exit status: 0 only if every check passed.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
PORT=${PORT:-5640}
MNT=${MNT:-/mnt/e9p}
EXTRA=""
PHASE=functional
MSIZE=${MSIZE:-8192}
SERVER_ARGS_GIVEN=${SERVER_ARGS+1}
SERVER_ARGS=${SERVER_ARGS:-"--conns 4 --waiting 1 --grace-ms 3000"}
while getopts "o:p:" o; do case $o in o) EXTRA=",$OPTARG";; p) PHASE=$OPTARG;; *) exit 2;; esac; done
case $PHASE in functional|recovery|length|m002|wdiag) ;; *) echo "bad phase"; exit 2;; esac

# SUDO and MOUNTINFO are test hooks, honoured only with E9P_TEST_STUBS=1
# (tests/test_script_guards.sh); a real run refuses any other value.
. "$ROOT/tests/lib_mount_owner.sh"
. "$ROOT/tests/lib_root_probe.sh"
. "$ROOT/tests/lib_msize.sh"
. "$ROOT/tests/lib_errno_oracle.sh"
. "$ROOT/tests/lib_env.sh"
. "$ROOT/tests/lib_wdiag.sh"

# H4: phase wdiag reproduces the historical parameters of M002-F A. Unset means
# "the historical value"; any other value stops the run before anything is touched.
if [ "$PHASE" = wdiag ]; then
  [ -n "$SERVER_ARGS_GIVEN" ] || SERVER_ARGS=$WD_SERVER_ARGS_REQUIRED
  EXPECT_NEGOTIATED=${EXPECT_NEGOTIATED-$WD_NEGOTIATED}
  wdiag_static_check "$MSIZE" "$EXPECT_NEGOTIATED" "$EXTRA" "$SERVER_ARGS" || { echo "ABORT: phase wdiag: $WD_WHY. Nothing was touched."; exit 1; }
fi

LEN_ON=1; case "$SERVER_ARGS" in *--no-length*) LEN_ON=0;; esac
MOUNT_OPTS="trans=tcp,port=$PORT,version=9p2000,cache=none,msize=$MSIZE$EXTRA"
pass=0; fail=0; SPID=""; SREF=""; TD_DONE=0; TD_RC=0

# ---- Phase 0: preconditions. Nothing is created, started or registered, and
# NO cleanup trap exists yet: an early exit here touches nothing of anyone's.
say() { printf '%s\n' "$*"; [ -n "${OUT:-}" ] && [ -d "$OUT" ] && printf '%s\n' "$*" >> "$OUT/results.txt"; return 0; }
mount_busy "$MNT"; rc=$?
if [ "$rc" = 0 ]; then
  echo "ABORT: $MNT is already a mount point (or has mounts below it). Not ours: nothing was touched."; exit 1
elif [ "$rc" != 1 ]; then
  echo "ABORT: cannot read $MOUNTINFO: not assuming $MNT is free. Nothing was touched."; exit 1
fi
# (a stub run uses a plain directory that holds the fake mount content)
if [ "$STUB_MODE" = 0 ] && [ -d "$MNT" ] && [ -n "$(ls -A "$MNT" 2>/dev/null)" ]; then echo "ABORT: $MNT is not empty"; exit 1; fi
if ss -ltn | grep -q ":$PORT "; then echo "ABORT: TCP port $PORT is in use"; exit 1; fi
if [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no 2>/dev/null)" ] && [ "${ALLOW_DIRTY:-0}" != 1 ]; then
  echo "ABORT: the working tree has uncommitted changes; results would not be reproducible from a SHA (ALLOW_DIRTY=1 overrides and is recorded)"; exit 1
fi
# One private output directory per run: nothing from an earlier run is overwritten.
RUN_ID=$(date -u +%Y%m%dT%H%M%SZ)-$$
OUT=${OUT:-$ROOT/build/mount-run/$RUN_ID-$PHASE}
mkdir -p "$(dirname "$OUT")" && mkdir "$OUT" || { echo "ABORT: $OUT exists or cannot be created"; exit 1; }
: > "$OUT/results.txt"
LOG=$OUT/server.log           # server -v log: Rerror/admit evidence for the oracle
BIN=$OUT/bin/e9p_synth_server
# shellcheck disable=SC2034  # read by tests/lib_errno_oracle.sh
PROBE=$OUT/bin/errno_probe
# A fresh build per run, into this run's directory, so the binaries are exactly
# the committed sources and are recorded by digest.
if [ "$STUB_MODE" = 1 ] && [ -n "${E9P_STUB_PREBUILT:-}" ]; then   # tests only: skip the compile
  mkdir -p "$OUT/bin" && cp "$E9P_STUB_PREBUILT/e9p_synth_server" "$E9P_STUB_PREBUILT/errno_probe" "$OUT/bin/" || { echo "ABORT: cannot copy the prebuilt test binaries"; exit 1; }
else
  make -C "$ROOT" BUILD="$OUT/bin" CFLAGS="-O2 -g" server errno_probe >"$OUT/build.log" 2>&1 || { echo "ABORT: build failed, see $OUT/build.log"; exit 1; }
fi
# The trusted digests are fixed HERE, immediately after the build, and are the
# only references used later (record, root-probe guard). Nothing redefines them.
# A digest that cannot be computed (or is not 64 hex digits) aborts HERE, before
# any privileged command: an empty reference must never "match" later.
SERVER_SHA=$(sha256_file "$BIN") || { echo "ABORT: cannot compute a valid sha256 of $BIN"; exit 1; }
PROBE_SHA=$(sha256_file "$PROBE") || { echo "ABORT: cannot compute a valid sha256 of $PROBE"; exit 1; }
readonly SERVER_SHA PROBE_SHA

say() { printf '%s\n' "$*" | tee -a "$OUT/results.txt"; }
ok()    { pass=$((pass+1)); say "PASS  $1"; }
bad()   { fail=$((fail+1)); say "FAIL  $1${2:+  [$2]}"; }
# run CMD with a 30 s limit (shell functions cannot go through timeout)
run()   { if declare -F "$1" >/dev/null; then "$@"; else timeout -k 2 30 "$@"; fi; }
# check DESC CMD...   passes when the command exits 0
check() { local d=$1 out; shift
          if out=$(run "$@" 2>&1); then ok "$d"; else bad "$d" "${out//$'\n'/ | }"; return 1; fi; }
alive() { [ "$(timeout -k 2 10 cat "$MNT/version" 2>/dev/null)" = "embedded-9p synth 0" ]; }
# shellcheck disable=SC2034  # read by tests/lib_errno_oracle.sh
ALIVE=alive
# Per-case diagnostic records (tests/lib_errno_oracle.sh) and the condition under
# which the mount may be touched again after a failed case: still exactly our
# registered mount, nothing mounted below it, mountinfo readable. Otherwise the
# state checks are SKIPPED and reported; nothing new is done to a mount in doubt.
DIAG_DIR=$OUT/diag; mkdir -p "$DIAG_DIR"
[ -d "$DIAG_DIR" ] && [ -w "$DIAG_DIR" ] && [ ! -L "$DIAG_DIR" ] || { echo "ABORT: cannot create the diagnostic directory $DIAG_DIR"; exit 1; }
# identity of the evidence directory (checked for every record and at the end)
DIAG_ID=$(stat -c %d:%i -- "$DIAG_DIR") || { echo "ABORT: cannot identify the diagnostic directory $DIAG_DIR"; exit 1; }
post_safe() {
  local rc
  SAFE_WHY=""
  _owned_still "$MNT" || { SAFE_WHY=$PRE_WHY; return 1; }
  mount_descendants "$MNT"; rc=$?
  case $rc in
    1) return 0;;
    0) SAFE_WHY="a mount exists below $MNT"; return 1;;
    *) SAFE_WHY="mountinfo is unreadable"; return 1;;
  esac
}
# shellcheck disable=SC2034  # read by tests/lib_errno_oracle.sh
SAFE=post_safe
# H1/H2: the oracle calls this when trust in the mount is lost or when a case
# cannot be recorded/judged. The body ends HERE; the EXIT trap runs only the
# protected cleanup (identity-checked umount, no new operation on the mount).
oracle_stop() { say "ABORT: $1"; say "      no further operation is made on the mount; only the protected cleanup follows"; exit 1; }
# shellcheck disable=SC2034
ORACLE_ABORT_HOOK=oracle_stop
eq()    { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1" "got '$2' want '$3'"; fi; }
# Every test below writes: never let one run outside OUR 9p mount.
require_mounted() { _owned_still "$MNT" || { say "ABORT: $MNT is not the 9p mount this run created"; exit 1; }; }

# ---- server: only the process this script started, identified by pid+start time
start_server() {
  "$BIN" --port "$PORT" $SERVER_ARGS -v 2>>"$OUT/server.log" &
  SPID=$!
  child_register SREF "$SPID" || return 1
  for _ in $(seq 50); do
    # the listener on our port must belong to OUR child, not just "something answers"
    if ss -ltnpH "sport = :$PORT" 2>/dev/null | grep -q "pid=$SPID,"; then return 0; fi
    child_alive "$SREF" || return 1
    sleep 0.1
  done
  return 1
}
stop_server() { [ -n "$SREF" ] || return 0
                local rc=0
                reap_child "$SREF" 3 || rc=1
                [ "$rc" = 0 ] && collect_child "$SPID"
                [ "$rc" = 0 ] && { SREF=""; SPID=""; }
                return "$rc"; }
do_mount()  { acquire_mount "$MNT" "$SUDO" timeout -k 2 30 mount -t 9p 127.0.0.1 "$MNT" -o "$MOUNT_OPTS"; }
do_umount() { release_mount "$MNT"; local rc=$?
              [ "$rc" = 1 ] && { force_release_mount "$MNT"; rc=$?; }
              return "$rc"; }
# Teardown is idempotent and its result is part of the verdict. Order matters:
# a STOPPED server would make umount hang, so resume it first; then every
# tracked child; then our own mounts; then the server; then our directories.
teardown() {
  [ "$TD_DONE" = 1 ] && return "$TD_RC"
  TD_DONE=1
  local rc=0
  exec 9<&- 8<&- 7<&-
  [ -n "$SREF" ] && child_alive "$SREF" && kill -CONT "$SPID" 2>/dev/null
  reap_tracked 3 || rc=1
  cleanup_mounts || rc=1
  stop_server || rc=1
  release_dirs || rc=1
  TD_RC=$rc
  return "$rc"
}
# Abnormal exits (ABORT, signals) also run the teardown, and a failed teardown
# turns an otherwise green exit into a failure.
on_exit() { local rc=$?
            teardown || { say "FAIL  cleanup left residue (see RESIDUE lines above); preserve the evidence and stop"
                          [ "$rc" = 0 ] && exit 1; }; }
# The trap exists only now: from here on cleanup works from what was ACQUIRED.
trap on_exit EXIT
trap 'exit 130' INT TERM
# Normal end: tear down FIRST so that residue is part of the reported result.
finish() {
  teardown || bad "cleanup" "residue left behind; see RESIDUE lines"
  say
  say "RESULT: $pass passed, $fail failed"
  [ "$fail" -eq 0 ]
  exit $?
}

say "== environment"
record_env
say "phase:  $PHASE   output: $OUT"
say "binary: server=$SERVER_SHA probe=$PROBE_SHA (digests taken right after the build)"
[ "$STUB_MODE" = 1 ] && say "WARN  STUB MODE: sudo and mountinfo are test doubles (E9P_TEST_STUBS=1). This is not a real run."
say "mount:  mount -t 9p 127.0.0.1 $MNT -o $MOUNT_OPTS"
say "server: $BIN --port $PORT $SERVER_ARGS"
# Separate calls: each privileged command is its own authorization item.
$SUDO modprobe 9pnet_fd || { say "ABORT: cannot load 9pnet_fd"; exit 1; }
$SUDO modprobe 9p || { say "ABORT: cannot load 9p"; exit 1; }
acquire_dir "$MNT" || exit 1
: > "$OUT/server.log"
start_server || { say "ABORT: the server this script started is not listening on $PORT"; exit 1; }

say "== mount"
do_mount || { say "ABORT: mount did not produce a mount we own"; exit 1; }
require_mounted
MOUNT_OPTS_NOW=$(mnt_options "$MNT")
say "mount line options: $MOUNT_OPTS_NOW"
ok "mount is ours and is 9p ($(mi_identity "$MNT"))"
# M04: every msize value comes from this run's evidence, none is assumed.
msize_collect "$OUT/server.log" "x x 9p $MOUNT_OPTS_NOW" "$MSIZE"
say "INFO  $M_DESC"
say "INFO  effective mount options: $MOUNT_OPTS_NOW"
say "INFO  server settings: $(grep -m1 'listening on' "$OUT/server.log")"
if [ "$STUB_MODE" = 1 ]; then
  say "INFO  stub mode: no kernel client sends a Tversion, so the msize cross-check is not applicable"
elif msize_check; then ok "msize values known and consistent"; else bad "msize values" "$MSIZE_WHY"; fi
MSIZE_DESC=$M_DESC

SKIP_BODY=0
[ "$STUB_MODE" = 1 ] && [ "${E9P_STUB_SKIP_BODY:-0}" = 1 ] && { SKIP_BODY=1; say "WARN  STUB MODE: phase bodies skipped; only the mount life cycle runs"; }
if [ "$PHASE" = functional ] && [ "$SKIP_BODY" = 0 ]; then
say "== ls / stat"
eq "ls root" "$(ls "$MNT" | tr '\n' ' ')" "gpio pattern private scratch secret sink status version "
check "ls -l" ls -l "$MNT"
ls -l "$MNT" >> "$OUT/results.txt" 2>&1
eq "ls gpio" "$(ls "$MNT/gpio" | tr '\n' ' ')" "button led "
check "ls -la" ls -la "$MNT"
check "stat file" stat "$MNT/version"
stat "$MNT/version" "$MNT/status" "$MNT/gpio" >> "$OUT/results.txt" 2>&1
eq "stat type of dir" "$(stat -c %F "$MNT/gpio")" "directory"
eq "stat perms version" "$(stat -c %a "$MNT/version")" "444"
eq "stat size of version" "$(stat -c %s "$MNT/version")" "$([ $LEN_ON = 1 ] && echo 20 || echo 0)"

say "INFO  status after ls/stat: $(cat "$MNT/status")"
say "== cat (declared length 0)"
eq "cat version" "$(cat "$MNT/version")" "embedded-9p synth 0"
eq "cat status is one 62-byte line" "$(cat "$MNT/status" | wc -c)" "62"
eq "cat led" "$(cat "$MNT/gpio/led")" "0"
eq "cat button" "$(cat "$MNT/gpio/button")" "0"
exp=$(python3 -c '
import sys
sys.stdout.buffer.write(bytes(((o*31) ^ (o>>8) ^ (o>>16)) & 0xff for o in range(1<<20)))' | md5sum | cut -d' ' -f1)
eq "cat pattern 1 MiB md5" "$(cat "$MNT/pattern" | md5sum | cut -d' ' -f1)" "$exp"
n0=$(grep -c "T116" "$OUT/server.log")
cat "$MNT/pattern" > /dev/null
say "INFO  1 MiB cat took $(( $(grep -c "T116" "$OUT/server.log") - n0 )) Tread frames ($MSIZE_DESC)"
n0=$(grep -c "T116" "$OUT/server.log")
dd if="$MNT/pattern" of=/dev/null bs=1M 2>/dev/null
say "INFO  dd bs=1M took $(( $(grep -c "T116" "$OUT/server.log") - n0 )) Tread frames ($MSIZE_DESC)"
t0=$(date +%s.%N); cat "$MNT/pattern" >/dev/null; t1=$(date +%s.%N)
say "INFO  1 MiB cat wall time: $(echo "$t1 - $t0" | bc) s ($MSIZE_DESC)"
eq "dd bs=512 pattern md5" "$(dd if="$MNT/pattern" bs=512 2>/dev/null | md5sum | cut -d' ' -f1)" "$exp"
eq "dd bs=1M pattern md5" "$(dd if="$MNT/pattern" bs=1M 2>/dev/null | md5sum | cut -d' ' -f1)" "$exp"
eq "dd bs=7 count=3 skip=2 (offset reads)" "$(dd if="$MNT/version" bs=7 skip=2 count=3 2>/dev/null)" "$(printf 'embedded-9p synth 0\n' | dd bs=7 skip=2 count=3 2>/dev/null)"

say "== writes"
check "echo 1 > led" bash -c "echo 1 > '$MNT/gpio/led'"
eq "led reads back 1" "$(cat "$MNT/gpio/led")" "1"
check "echo 0 > led" bash -c "echo 0 > '$MNT/gpio/led'"
eq "led reads back 0" "$(cat "$MNT/gpio/led")" "0"
# The kernel maps the server's "Invalid argument" to EIO (measured, kernel
# 6.12, docs/results/functional-64fids.txt); the Rerror text in the server log
# is what ties that EIO to the server's refusal and not to a failed link.
STATE_PATHS="$MNT/gpio/led" expect_errno "echo 2 > led is rejected" write EIO "118:Invalid argument" open "$MNT/gpio/led" wronly,trunc $'2\n'
eq "led unchanged after bad write" "$(cat "$MNT/gpio/led")" "0"
check "echo hello > scratch" bash -c "echo hello > '$MNT/scratch'"
eq "scratch reads back" "$(cat "$MNT/scratch")" "hello"
check "overwrite shorter (O_TRUNC)" bash -c "echo hi > '$MNT/scratch'"
eq "scratch after truncating rewrite" "$(cat "$MNT/scratch")" "hi"
check "append >> scratch" bash -c "echo more >> '$MNT/scratch'"
say "INFO  scratch after append: $(tr '\n' '|' < "$MNT/scratch")"
head -c 16384 /dev/urandom > "$OUT/rand16k"
check "dd 16 KiB into scratch" dd if="$OUT/rand16k" of="$MNT/scratch" bs=4096 2>/dev/null
check "16 KiB scratch round trip" cmp "$OUT/rand16k" "$MNT/scratch"
STATE_PATHS="$MNT/scratch" expect_errno "write at scratch capacity" pwrite ENOSPC "118:No space left on device" pwrite "$MNT/scratch" 16384 4096
check "write to sink" bash -c "head -c 100000 /dev/zero > '$MNT/sink'"

say "== rejected writes leave state unchanged"
echo 1 > "$MNT/gpio/led"
for badv in "11" "x" "10" $'1\n\n'; do
  STATE_PATHS="$MNT/gpio/led" expect_errno "rejected led write '${badv//$'\n'/\\n}'" write EIO "118:Invalid argument" open "$MNT/gpio/led" wronly,trunc "$badv"
done
check "empty rewrite of led is accepted (open O_TRUNC, no data)" bash -c "printf '' > '$MNT/gpio/led'"
eq "led still 1 after rejected writes" "$(cat "$MNT/gpio/led")" "1"
echo 0 > "$MNT/gpio/led"
head -c 100 /dev/urandom > "$OUT/r100"; cat "$OUT/r100" > "$MNT/scratch"
before=$(md5sum < "$MNT/scratch")
dd if=/dev/zero of="$MNT/scratch" bs=1 count=4 seek=16384 conv=notrunc 2>/dev/null
eq "scratch unchanged after write at capacity" "$(md5sum < "$MNT/scratch")" "$before"
echo x > "$MNT/version" 2>/dev/null
eq "version unchanged after refused write" "$(cat "$MNT/version")" "embedded-9p synth 0"

say "== directories"
eq "cd gpio; ls .." "$(cd "$MNT/gpio" && ls .. | tr '\n' ' ')" "gpio pattern private scratch secret sink status version "
eq "pwd in gpio" "$(cd "$MNT/gpio" && pwd -P)" "$MNT/gpio"
eq "cd ../gpio/.." "$(cd "$MNT/gpio/../gpio/.." && pwd -P)" "$MNT"
eq "cd .. above mount root" "$(cd "$MNT" && cd .. && pwd -P)" "$(dirname "$MNT")"
eq "path with .. in the middle" "$(cat "$MNT/gpio/../version")" "embedded-9p synth 0"
expect_errno "cd into a file" chdir ENOTDIR - chdir "$MNT/version"
expect_errno "stat missing file" stat ENOENT - stat "$MNT/nothere"

say "== permissions (as $(id -un))"
# Errnos below are the ones measured in docs/results/functional-*.txt. For an
# ordinary user the kernel may refuse before the server is asked, so no Rerror
# is demanded ("-"); the state and survival checks still apply.
STATE_PATHS="$MNT/version" expect_errno "write to read-only file" open EACCES - open "$MNT/version" wronly,creat,trunc
expect_errno "read 0600 file"           open    EACCES - read "$MNT/secret"
expect_errno "list unsearchable dir"    opendir EACCES - opendir "$MNT/private"
expect_errno "read file in 0700 dir"    open    EACCES - read "$MNT/private/inside"
expect_errno "read a write-only file"   open    EACCES - read "$MNT/sink"
ABSENT_PATHS="$MNT/newfile" expect_errno "touch new file (create)" open EACCES - open "$MNT/newfile" wronly,creat
ABSENT_PATHS="$MNT/newdir" expect_errno "mkdir" mkdir EACCES - mkdir "$MNT/newdir"
STATE_PATHS="$MNT/scratch" expect_errno "rm" unlink EACCES - unlink "$MNT/scratch"
STATE_PATHS="$MNT/scratch" expect_errno "chmod" chmod EPERM - chmod "$MNT/scratch" 600
say "== permissions (as root: kernel allows, the SERVER must refuse)"
# Root runs the probe through sudo. Before each such call: the probe binary must
# be the one built for this run (digest, owner, not writable by others) and the
# mount must still be ours. The operations are READ-ONLY (open without
# O_CREAT/O_TRUNC), so a server bug cannot make root modify anything.
# The guard runs immediately before EVERY privileged invocation (see
# run_probe in lib_errno_oracle.sh): exact binary digest (fixed right after the
# build), owner, mode, location, our mount identity and an allow-list of exactly
# the three read-only operations.
# root_probe_guard: tests/lib_root_probe.sh
root_expect() { # DESC STAGE ERRNO SPEC PROBE_ARGS...
  PROBE_PREFIX="$SUDO" PROBE_GUARD=root_probe_guard expect_errno "$@"
}
STATE_PATHS="$MNT/version" root_expect "root reads 0600 file"     open    EACCES "*:permission denied" read "$MNT/secret"
STATE_PATHS="$MNT/version" root_expect "root lists unsearchable"  opendir EACCES "*:permission denied" opendir "$MNT/private"
# open for writing WITHOUT creating, truncating or writing anything
STATE_PATHS="$MNT/version" root_expect "root opens read-only file for writing" open EACCES "*:permission denied" open "$MNT/version" wronly

say "== fsync"
check "fsync on scratch (python os.fsync)" python3 -c "
import os
fd=os.open('$MNT/scratch', os.O_RDWR|os.O_TRUNC); os.write(fd,b'sync\n'); os.fsync(fd); os.close(fd)"
check "dd conv=fsync" dd if=/dev/zero of="$MNT/scratch" bs=512 count=2 conv=fsync 2>/dev/null
r=$(python3 -c "
import os
fd=os.open('$MNT/gpio', os.O_RDONLY); os.fsync(fd); os.close(fd)" 2>&1 | tail -1)
say "INFO  fsync on a directory: ${r:-ok} (EINVAL comes from the kernel: v9fs directories have no fsync op)"

say "== repeated and concurrent access"
bad_loops=0
for i in $(seq 300); do [ "$(cat "$MNT/version")" = "embedded-9p synth 0" ] || bad_loops=$((bad_loops+1)); done
eq "300 sequential cats" "$bad_loops" "0"
for i in $(seq 100); do ls -l "$MNT" >/dev/null 2>&1 || bad_loops=$((bad_loops+1)); done
eq "100 sequential ls -l" "$bad_loops" "0"
# Background workers are recorded by pid and start time and are reaped with
# their descendants; the waits are bounded.
wait_workers() { local i; for ((i = 0; i < ${1:-1200}; i++)); do
                   local alive=0 r; for r in "${WORKERS[@]:-}"; do [ -n "$r" ] && child_alive "$r" && alive=1; done
                   [ "$alive" = 0 ] && break; sleep 0.1; done
                 for r in "${WORKERS[@]:-}"; do [ -n "$r" ] && { reap_child "$r" 3 || bad "worker $r did not end"; }; done
                 WORKERS=(); }
WORKERS=(); : > "$OUT/conc.err"
for w in $(seq 8); do
  ( for i in $(seq 100); do
      [ "$(cat "$MNT/version")" = "embedded-9p synth 0" ] || echo "w$w cat $i" >> "$OUT/conc.err"
      { echo $((i%2)) > "$MNT/gpio/led"; } 2>>"$OUT/conc.err"
      cat "$MNT/gpio/led" >/dev/null 2>>"$OUT/conc.err"
      ls "$MNT/gpio" >/dev/null 2>>"$OUT/conc.err"
    done ) &
  track_child $! && WORKERS+=("$LAST_REF") || bad "cannot track worker $w"
done
wait_workers 1200
eq "8 parallel workers x 100 rounds, no errors" "$(wc -c < "$OUT/conc.err")" "0"
for w in $(seq 4); do ( md5sum < "$MNT/pattern" > "$OUT/par$w.md5" ) &
  track_child $! && WORKERS+=("$LAST_REF") || bad "cannot track reader $w"
done
wait_workers 600
eq "4 parallel 1 MiB reads agree" "$(cat "$OUT"/par?.md5 | sort -u | wc -l)" "1"
eq "parallel read content is right" "$(cut -d' ' -f1 "$OUT/par1.md5")" "$exp"

say "== FID peak"
python3 - <<PYEOF >> "$OUT/results.txt" 2>&1
import os
fds = []
names = ['version', 'status', 'gpio/led', 'gpio/button', 'scratch', 'pattern']
print("INFO  status before: " + open('$MNT/status').read().strip())
try:
    for i in range(60):
        fds.append(os.open('$MNT/' + names[i % len(names)], os.O_RDONLY))
    print("INFO  opened 60 descriptors at once")
except OSError as e:
    print("INFO  descriptor #%d failed: %s" % (len(fds) + 1, e))
try:
    print("INFO  status while holding %d fds: %s" % (len(fds), open('$MNT/status').read().strip()))
except OSError as e:
    print("INFO  status unreadable while the fid table is full: %s" % e)
for fd in fds:
    os.close(fd)
print("INFO  status after closing:    " + open('$MNT/status').read().strip())
PYEOF
check "mount still healthy after fid pressure" cat "$MNT/version"

say "== tail"
printf 'a\nb\nc\n' > "$MNT/scratch"
for c in "tail $MNT/version" "tail -n 1 $MNT/version" "tail -c 5 $MNT/version" "tail $MNT/status" "tail -n 1 $MNT/scratch" "tail -n 2 $MNT/scratch" "tail -c 3 $MNT/scratch" "tail -n +2 $MNT/scratch" "tail -c +1 $MNT/version"; do
  r=$(timeout 10 $c 2>&1 | tr '\n' '|'); say "INFO  $c -> '$r'"
done
r=$(timeout -k 2 3 tail -f "$MNT/version" 2>&1 | tr '\n' '|'); say "INFO  tail -f version (3 s) -> '$r'"
r=$(timeout -k 2 3 tail -F "$MNT/status" 2>&1 | tr '\n' '|'); say "INFO  tail -F status (3 s) -> '$r'"

say "INFO  final status: $(cat "$MNT/status")"
fi
if [ "$PHASE" = length ] && [ "$SKIP_BODY" = 0 ]; then
# With LEN_ON=0 (no length callback) nothing is judged: results are recorded.
jeq() { if [ $LEN_ON = 1 ]; then eq "$@"; else say "INFO  [no-length] $1: got '$2' (would want '$3')"; fi; }
say "== reported sizes"
jeq "stat size version" "$(stat -c %s "$MNT/version")" 20
jeq "stat size status"  "$(stat -c %s "$MNT/status")" 62
jeq "stat size pattern" "$(stat -c %s "$MNT/pattern")" 1048576
jeq "stat size led"     "$(stat -c %s "$MNT/gpio/led")" 2
jeq "stat size sink"    "$(stat -c %s "$MNT/sink")" 0
jeq "stat size of a directory" "$(stat -c %s "$MNT/gpio")" 0
jeq "ls -l shows the size of version" "$(ls -l "$MNT/version" | awk '{print $5}')" 20
exp=$(python3 -c '
import sys
sys.stdout.buffer.write(bytes(((o*31) ^ (o>>8) ^ (o>>16)) & 0xff for o in range(1<<20)))' | md5sum | cut -d' ' -f1)
eq "cat pattern md5 with real size" "$(cat "$MNT/pattern" | md5sum | cut -d' ' -f1)" "$exp"
eq "cat version with real size" "$(cat "$MNT/version")" "embedded-9p synth 0"
eq "wc -c version" "$(wc -c < "$MNT/version")" 20
eq "head -c 5 version" "$(head -c 5 "$MNT/version")" "embed"

say "== copy tools"
cp "$MNT/pattern" "$OUT/cp.pattern" && eq "cp pattern md5" "$(md5sum < "$OUT/cp.pattern" | cut -d' ' -f1)" "$exp" || bad "cp pattern"
cp "$MNT/version" "$OUT/cp.version" && eq "cp version" "$(cat "$OUT/cp.version")" "embedded-9p synth 0" || bad "cp version"
cp "$MNT/status" "$OUT/cp.status" && eq "cp status is 62 bytes" "$(wc -c < "$OUT/cp.status")" 62 || bad "cp status"
dd if="$MNT/pattern" of="$OUT/dd.pattern" bs=4096 2>/dev/null; eq "dd pattern md5" "$(md5sum < "$OUT/dd.pattern" | cut -d' ' -f1)" "$exp"
r=$(python3 -c "
import mmap,os
fd=os.open('$MNT/version',os.O_RDONLY); m=mmap.mmap(fd,0,prot=mmap.PROT_READ); print(m[:5])" 2>&1 | tail -1)
say "INFO  mmap of a file (cache=none): $r"

say "== finite mutable content: scratch"
printf 'hi\n' > "$MNT/scratch"
jeq "size after write" "$(stat -c %s "$MNT/scratch")" 3
echo more >> "$MNT/scratch"
say "INFO  after one append: $(tr '\n' '|' < "$MNT/scratch") (size $(stat -c %s "$MNT/scratch"))"
jeq "append lands at the end" "$(tr '\n' '|' < "$MNT/scratch")" "hi|more|"
for i in 1 2 3 4 5 6 7 8 9 10; do echo "line$i" >> "$MNT/scratch"; done
jeq "11 appends give 12 lines" "$(wc -l < "$MNT/scratch")" 12
jeq "size follows appends" "$(stat -c %s "$MNT/scratch")" "$(wc -c < "$MNT/scratch")"
: > "$MNT/scratch"
jeq "size after ': >'" "$(stat -c %s "$MNT/scratch")" 0
echo abcdef > "$MNT/scratch"
truncate -s 3 "$MNT/scratch" 2>/dev/null
say "INFO  truncate -s 3 of 'abcdef': content '$(tr '\n\0' '|~' < "$MNT/scratch")' size $(stat -c %s "$MNT/scratch")"
jeq "truncate shrinks" "$(stat -c %s "$MNT/scratch")" 3
truncate -s 6 "$MNT/scratch" 2>/dev/null
jeq "truncate extends (zero filled)" "$(head -c 6 "$MNT/scratch" | od -An -tx1 | tr -d ' \n')" "616263000000"
printf 'a\nb\nc\nd\n' > "$MNT/scratch"
jeq "tail -n 2" "$(tail -n 2 "$MNT/scratch" | tr '\n' '|')" "c|d|"
jeq "tail -c 4" "$(tail -c 4 "$MNT/scratch" | tr '\n' '|')" "c|d|"
jeq "tail -n +3" "$(tail -n +3 "$MNT/scratch" | tr '\n' '|')" "c|d|"

say "== tail -f on growing content (scratch, appended through the mount)"
printf 'start\n' > "$MNT/scratch"
tail -f "$MNT/scratch" > "$OUT/tailf.scratch" 2>&1 &
track_child $! && tp=$LAST_REF || { bad "cannot track tail"; tp=""; }
sleep 1.5
for i in 1 2 3 4 5; do echo "add$i" >> "$MNT/scratch"; sleep 0.6; done
sleep 1; reap_child "$tp" 3
say "INFO  tail -f scratch output: $(tr '\n' '|' < "$OUT/tailf.scratch")"
jeq "tail -f shows start + 5 appends once each" "$(tr '\n' ' ' < "$OUT/tailf.scratch")" "start add1 add2 add3 add4 add5 "

say "== tail -f on instantaneous state (same width, changes)"
before=$(cat "$MNT/gpio/button")
tail -f "$MNT/gpio/button" > "$OUT/tailf.button" 2>&1 &
track_child $! && tp=$LAST_REF || { bad "cannot track tail"; tp=""; }
sleep 1.5; signal_child "$SREF" USR1; sleep 1.5; signal_child "$SREF" USR1; sleep 1.5; signal_child "$SREF" USR1
sleep 1; reap_child "$tp" 3
say "INFO  button before: $before, after 3 toggles: $(cat "$MNT/gpio/button")"
say "INFO  tail -f button output: $(tr '\n' '|' < "$OUT/tailf.button")  (the file changed three times)"
eq "cat sees each state change at once (cache=none)" "$(cat "$MNT/gpio/button")" "$([ "$before" = 0 ] && echo 1 || echo 0)"
timeout -k 2 5 tail -f "$MNT/status" > "$OUT/tailf.status" 2>&1
say "INFO  tail -f status (5 s): $(tr '\n' '|' < "$OUT/tailf.status")"
timeout -k 2 4 tail -f "$MNT/version" > "$OUT/tailf.version" 2>&1
say "INFO  tail -f version (4 s): $(tr '\n' '|' < "$OUT/tailf.version")"
say "INFO  final status: $(cat "$MNT/status")"
fi

if [ "$PHASE" = m002 ] && [ "$SKIP_BODY" = 0 ]; then
# Post-M001/M002 validation (docs/linux-mount-m002.md). NOT yet run: needs 00i's
# authorization for mount/umount. Start the server with a short setup window:
#   SERVER_ARGS="--conns 4 --waiting 1 --grace-ms 3000 --setup-ms 3000"
SETUP_MS=$(sed -n 's/.*setup=\([0-9]*\)ms.*/\1/p' "$OUT/server.log" | head -n 1)
say "INFO  server setup window: ${SETUP_MS:-unknown} ms"
case ${SETUP_MS:-0} in ''|0|[1-9]|[1-9][0-9]|[1-9][0-9][0-9]) say "ABORT: phase m002 needs --setup-ms >= 1000"; exit 1;; esac
WAIT_S=$(( SETUP_MS / 1000 + 3 ))

say "== B03: established mount idles beyond the setup window"
check "version reads before idling" test "$(cat "$MNT/version")" = "embedded-9p synth 0"
sleep "$WAIT_S"
eq "mount still works after ${WAIT_S}s idle (window ${SETUP_MS} ms)" "$(timeout 10 cat "$MNT/version")" "embedded-9p synth 0"
eq "no setup deadline fired for the mount" "$(grep -c 'setup deadline expired' "$LOG")" "0"

say "== B03: a silent TCP client is reaped; the mount is unaffected"
exec 7<>"/dev/tcp/127.0.0.1/$PORT" || bad "open silent connection"
t0=$(date +%s%3N)
timeout $(( WAIT_S + 5 )) cat <&7 >/dev/null; rc=$?
t1=$(date +%s%3N)
exec 7<&- 7>&-
eq "server closed the silent connection (cat saw EOF, not a timeout)" "$rc" "0"
elapsed=$(( t1 - t0 ))
say "INFO  silent connection closed after $elapsed ms (window $SETUP_MS ms)"
if [ "$elapsed" -ge $(( SETUP_MS - 200 )) ] && [ "$elapsed" -le $(( SETUP_MS + 1500 )) ]; then ok "closed at the deadline (+/- tolerance)"; else bad "closed at the deadline" "$elapsed ms vs $SETUP_MS"; fi
eq "exactly one setup deadline in the server log" "$(grep -c 'setup deadline expired' "$LOG")" "1"
eq "mount unaffected by the reaped client" "$(cat "$MNT/version")" "embedded-9p synth 0"

say "== M001-R: listing, redirection, short rewrite, append, truncate (with lengths)"
eq "ls root" "$(ls "$MNT" | tr '\n' ' ')" "gpio pattern private scratch secret sink status version "
check "echo 1 > led" bash -c "echo 1 > '$MNT/gpio/led'"
eq "led reads 1" "$(cat "$MNT/gpio/led")" "1"
check "echo 0 > led" bash -c "echo 0 > '$MNT/gpio/led'"
printf 'abcdef\n' > "$MNT/scratch"
eq "scratch size after write" "$(stat -c %s "$MNT/scratch")" "7"
printf 'hi\n' > "$MNT/scratch"
eq "short rewrite: content" "$(cat "$MNT/scratch")" "hi"
eq "short rewrite: size (no stale tail)" "$(stat -c %s "$MNT/scratch")" "3"
echo more >> "$MNT/scratch"
eq "append: content" "$(tr '\n' '|' < "$MNT/scratch")" "hi|more|"
eq "append: size" "$(stat -c %s "$MNT/scratch")" "8"
truncate -s 3 "$MNT/scratch"
eq "truncate -s 3: content" "$(tr '\n' '|' < "$MNT/scratch")" "hi|"
eq "truncate -s 3: size" "$(stat -c %s "$MNT/scratch")" "3"
truncate -s 6 "$MNT/scratch"
eq "truncate -s 6 zero-fills" "$(od -An -tx1 < "$MNT/scratch" | tr -d ' \n')" "68690a000000"
eq "truncate -s 6: size" "$(stat -c %s "$MNT/scratch")" "6"
: > "$MNT/scratch"
eq "': >' size" "$(stat -c %s "$MNT/scratch")" "0"
printf 'keep\n' > "$MNT/scratch"
# Provider obligation: a refused truncate changes neither content nor length.
# The kernel's errno for the server's "No space left on device" is OBSERVED.
STATE_PATHS="$MNT/scratch" observe_errno "truncate beyond capacity is refused" truncate "126:No space left on device" truncate "$MNT/scratch" 20000
eq "scratch kept after refused truncate: content" "$(cat "$MNT/scratch")" "keep"
eq "scratch kept after refused truncate: size" "$(stat -c %s "$MNT/scratch")" "5"

say "== M001-R: name with an invalid UTF-8 byte (errno OBSERVED, not assumed)"
INV_L0=$(wc -l < "$LOG")
observe_errno "stat of a name with byte 0xFF" stat "-" stat "$MNT/bad"$'\xff'
observe_errno "open of a name with byte 0xFF" open "-" open "$MNT/bad"$'\xff' rdonly
eq "mount works after invalid names" "$(cat "$MNT/version")" "embedded-9p synth 0"
say "INFO  Rerror texts the server logged since those two calls: $(tail -n +$((INV_L0 + 1)) "$LOG" | grep -o 'Rerror "[^"]*"' | sort | uniq -c | tr '\n' ';')"
fi

# The mount life cycle of the functional phase (also run in stub mode).
if [ "$PHASE" = functional ]; then
say "== umount / remount x20"
if do_umount; then ok "umount"; else bad "umount" "see ABORT/RESIDUE lines"; fi
eq "our mount is gone" "$(mi_count "$MNT")" "0"
n=0; cyc_bad=""
for i in $(seq 20); do
  if ! do_mount; then cyc_bad="cycle $i: mount failed"; break; fi
  [ "$(timeout -k 2 10 cat "$MNT/version")" = "embedded-9p synth 0" ] && n=$((n+1))
  if ! do_umount; then cyc_bad="cycle $i: umount failed, stopping before another mount can stack"; break; fi
done
[ -z "$cyc_bad" ] || say "ABORT: $cyc_bad"
eq "20 mount/read/umount cycles" "$n" "20"
[ -z "$cyc_bad" ] || exit 1

fi

if [ "$PHASE" = wdiag ] && [ "$SKIP_BODY" = 0 ]; then
say "== write diagnostics (immediate vs deferred error)"
# ---- gate: the configuration of M002-F A, shown by THIS run's evidence, before
# the first write. A divergence ends the run here.
if [ "$STUB_MODE" = 1 ]; then
  # test doubles: E9P_STUB_WIRE="PEER REQUESTED ACCEPTED NEGOTIATED" stands for what a
  # kernel client would have put on the wire and in the mount line.
  [ -n "${E9P_STUB_WIRE:-}" ] || { say "ABORT: STUB MODE needs E9P_STUB_WIRE to run the wdiag body"; exit 1; }
  read -r _sp _sr _sa _sn <<<"$E9P_STUB_WIRE"
  printf '[1.000]   %s Tversion msize=%s -> Rversion msize=%s\n' "$_sp" "$_sr" "$_sa" >> "$OUT/server.log"
  msize_collect "$OUT/server.log" "x x 9p msize=$_sn,trans=tcp" "$MSIZE"
fi
wdiag_wire_gate "$OUT/server.log" || { say "ABORT: phase wdiag: $WD_WHY. No diagnostic write was made."; exit 1; }
say "INFO  gate passed: $M_DESC; connection $SESSION_PEER; iounit $WIRE_IOUNIT (4072 + 24 = 4096)"
# In this phase the records are part of the result: the directory must stay the one
# that was created, every record must be written, completed and read back, and the
# ten expected records must be there at the end (diag_verify_all).
# shellcheck disable=SC2034  # read by tests/lib_errno_oracle.sh
DIAG_REQUIRED=1
# A failure of the session, of the state sampling or of the connection ends the body;
# a divergence of the client or of the server's answer is a diagnostic result.
# shellcheck disable=SC2034
ORACLE_STRICT=1
# Every case is independent (its own open file), starts from a VERIFIED state, runs
# to completion and keeps its record in $DIAG_DIR whether it passes or not. The
# expectations are those of the functional phase and are NOT relaxed: a write that
# returns 0 bytes, or any other short count, fails the client verdict. Each wseq call
# is open, ONE write, fstat, optional fsync, close; the DIAG lines show which call,
# if any, carried the error. A failed preparation, a failed control, a lost mount or
# an incomplete record ends the body at once (oracle_stop).
head -c 16384 /dev/urandom > "$OUT/rand16k" || { say "ABORT: cannot create the reference content"; exit 1; }
REF_SHA=$(sha256_file "$OUT/rand16k") && [ "$(stat -c %s "$OUT/rand16k")" = 16384 ] || { say "ABORT: the 16 KiB reference is not what it should be"; exit 1; }
wd_stop() { say "ABORT: $1"; say "      no further operation is made on the mount; only the protected cleanup follows"; exit 1; }
# a preparation: the mount must still be ours, the step is bounded, and its result is read back
wd_need() { # DESC CMD...
  local d=$1; shift
  post_safe || wd_stop "trust in the mount was lost before the preparation '$d' ($SAFE_WHY)"
  CTL_WHY=""
  "$@" || wd_stop "preparation failed: $d: ${CTL_WHY:-no reason}"
  say "INFO  prepared and verified: $d"
}
wd_ctl() { expect_write_ok "$@" || wd_stop "control failed: $1; the refusal results would mean nothing (see $DIAG_DIR)"; }
wd_prep_ref_scratch() { wd_prep_scratch "$MNT" "$OUT/rand16k" 16384 "$REF_SHA"; }
STATE_PATHS=""
# fills that really change the reference and differ from each other
FILL1=$(pick_fill "$OUT/rand16k" 0 1 "") || wd_stop "no fill letter changes the reference"
FILL2=$(pick_fill "$OUT/rand16k" 0 4072 "$FILL1") || wd_stop "no fill letter changes the reference"
FILL3=$(pick_fill "$OUT/rand16k" 0 4072 "$FILL1$FILL2") || wd_stop "no fill letter changes the reference"
say "-- controls: writes that must succeed (sizes 1 and iounit = msize 4096 - 24)"
wd_need "led = 0" wd_prep_led0 "$MNT"
CTL_PRE=(chk_content "$MNT/gpio/led" 0); CTL_POST=(chk_content "$MNT/gpio/led" 1)
STATE_PATHS="$MNT/gpio/led" wd_ctl "led '1' via write(), no error expected" wseq "$MNT/gpio/led" wronly,trunc - $'1\n'
wd_need "led = 0" wd_prep_led0 "$MNT"
wd_need "scratch = reference" wd_prep_ref_scratch
CTL_PRE=(chk_file "$MNT/scratch" 16384 "$REF_SHA"); CTL_POST=(chk_file "$MNT/scratch" 16384 "$(overlay_sha "$OUT/rand16k" 0 1 "$FILL1")")
STATE_PATHS="$MNT/scratch" wd_ctl "scratch 1 byte at offset 0" wseq "$MNT/scratch" wronly 0 "@1:$FILL1"
wd_need "scratch = reference" wd_prep_ref_scratch
CTL_PRE=(chk_file "$MNT/scratch" 16384 "$REF_SHA"); CTL_POST=(chk_file "$MNT/scratch" 16384 "$(overlay_sha "$OUT/rand16k" 0 4072 "$FILL2")")
STATE_PATHS="$MNT/scratch" wd_ctl "scratch 4072 bytes at offset 0" wseq "$MNT/scratch" wronly 0 "@4072:$FILL2"
wd_need "scratch = reference" wd_prep_ref_scratch
CTL_PRE=(chk_file "$MNT/scratch" 16384 "$REF_SHA"); CTL_POST=(chk_file "$MNT/scratch" 16384 "$(overlay_sha "$OUT/rand16k" 0 4072 "$FILL3")")
STATE_PATHS="$MNT/scratch" wd_ctl "scratch 4072 bytes at offset 0 + fsync" wseq "$MNT/scratch" wronly 0 "@4072:$FILL3" fsync
say "-- refusals by the server: does the error reach the client, and when?"
# Each refusal starts from the verified starting state (not from what the previous one left).
wd_refuse_led() { # DESC SPEC-ARGS...
  wd_need "led = 0" wd_prep_led0 "$MNT"
  CTL_PRE=(chk_content "$MNT/gpio/led" 0); CTL_POST=(chk_content "$MNT/gpio/led" 0)
  STATE_PATHS="$MNT/gpio/led" expect_errno "$1" write EIO "118:Invalid argument" "${@:2}"
}
wd_refuse_scratch() {
  wd_need "scratch = reference" wd_prep_ref_scratch
  CTL_PRE=(chk_file "$MNT/scratch" 16384 "$REF_SHA"); CTL_POST=(chk_file "$MNT/scratch" 16384 "$REF_SHA")
  STATE_PATHS="$MNT/scratch" expect_errno "$1" pwrite ENOSPC "118:No space left on device" "${@:2}"
}
wd_refuse_led     "wdiag led '2\\n' write()" wseq "$MNT/gpio/led" wronly,trunc - $'2\n'
wd_refuse_led     "wdiag led '2\\n' write() + fsync" wseq "$MNT/gpio/led" wronly,trunc - $'2\n' fsync
wd_refuse_led     "wdiag led 'x' write()" wseq "$MNT/gpio/led" wronly,trunc - x
wd_refuse_scratch "wdiag scratch 1 byte past capacity" wseq "$MNT/scratch" wronly 16384 @1
wd_refuse_scratch "wdiag scratch 4096 past capacity" wseq "$MNT/scratch" wronly 16384 @4096
wd_refuse_scratch "wdiag scratch 4096 past capacity + fsync" wseq "$MNT/scratch" wronly 16384 @4096 fsync
# No positive result without the ten complete records: four controls, six refusals.
diag_verify_all 10 || wd_stop "INCONCLUSIVE: the evidence is not complete at the end: $REC_WHY"
say "INFO  ten complete records verified (four controls, six refusals)"
say "INFO  records: $DIAG_DIR (one file per case; the server log lines carry tag, fid, offset and count, never payload; the complete server log is $OUT/server.log)"
fi

if [ "$PHASE" = recovery ]; then
say "== disconnect and recovery"
# Everything here is measured with the monotonic clock. The mount made at the
# top of the script (and registered as ours) is the one scenario A uses; every
# later scenario remounts only after the previous mount was verifiably released.
mount_or_abort() { do_mount || { say "ABORT: cannot (re)mount; stopping before anything stacks"; exit 1; }; require_mounted; }
umount_or_abort() { do_umount || { say "ABORT: cannot unmount our mount; stopping (see ABORT/RESIDUE lines)"; exit 1; }; }
# The server this script started, killed on purpose, only if it is still the
# recorded process; then forget it so cleanup never signals a recycled pid.
kill_server_9() { signal_child "$SREF" KILL; wait_child_exit "$SREF" 5 || say "RESIDUE: the server did not die after KILL"
                  child_alive "$SREF" || { collect_child "$SPID"; SREF=""; SPID=""; }; }
# A reader process of THIS script: the process IS cat (no wrapper shell), so the
# recorded pid and start time are the reader's own and no descendant exists.
bg_cat() { cat "$MNT/version" > "$OUT/$1.out" 2>&1 &
           BGPID=$!
           # A reader that already ended cannot be recorded; that is a result
           # (it did not block), not an error: wait_bg collects its status.
           if track_child "$BGPID"; then BGREF=$LAST_REF; else BGREF=""; fi; }
# wait_bg STEM [SECS]: tests/lib_mount_owner.sh (bounded; never waits for a reader it cannot show gone)

say "-- A. server SIGKILL under a live mount (peer closed: FIN/RST)"
require_mounted   # the initial mount, registered as ours
exec 9< "$MNT/scratch"
t0=$(mono_ms); kill_server_9
r=$(timeout -k 2 30 ls "$MNT" 2>&1); rc=$?; t1=$(mono_ms)
say "INFO  ls after SIGKILL: rc=$rc after $((t1-t0)) ms: '${r//$'\n'/ | }'"
r=$(timeout -k 2 30 cat "$MNT/version" 2>&1); say "INFO  cat after SIGKILL: rc=$? '${r//$'\n'/ | }'"
exec 9<&-
t0=$(mono_ms)
release_mount "$MNT"; rc=$?
if [ "$rc" = 0 ]; then say "INFO  plain umount worked after $(( $(mono_ms)-t0 )) ms"
elif [ "$rc" = 1 ]; then say "INFO  plain umount failed/hung; recovery lazy/forced umount of OUR mount"; force_release_mount "$MNT"
else say "ABORT: refusing to touch the mount (rc=$rc)"; exit 1; fi
eq "stale mount removed" "$(mi_count "$MNT")" "0"
start_server && ok "server restarted" || { bad "server restarted"; exit 1; }
mount_or_abort
eq "read works after remount" "$(timeout -k 2 20 cat "$MNT/version")" "embedded-9p synth 0"
umount_or_abort

say "-- B. server frozen (SIGSTOP): TCP connection stays up, nothing answers"
mount_or_abort
signal_child "$SREF" STOP
rm -f "$OUT/b.rc"
t0=$(mono_ms)
bg_cat b
sleep 8
if ! child_alive "$BGREF"; then say "INFO  cat finished while the server was frozen"
else say "INFO  cat still blocked after 8 s with the server frozen (no client-side timeout)"; fi
state=$(ps -o stat= -p "$BGPID" 2>/dev/null)
say "INFO  blocked reader: pid=$BGPID state=${state:-gone}"
signal_child "$BGREF" TERM; sleep 3
if child_alive "$BGREF"; then say "INFO  SIGTERM does not remove the blocked reader after 3 s"; else say "INFO  SIGTERM removed the blocked reader"; fi
t1=$(mono_ms); signal_child "$SREF" CONT
wait_bg b 10 || bad "reader b" "not confirmed gone"
say "INFO  after SIGCONT the reader ended in $(( $(cat "$OUT/b.t" 2>/dev/null || mono_ms) - t1 )) ms, rc=$(cat "$OUT/b.rc" 2>/dev/null)"
eq "mount usable again after the server resumes" "$(timeout -k 2 20 cat "$MNT/version")" "embedded-9p synth 0"
umount_or_abort

say "-- C. server frozen, then killed: how fast do waiting clients learn it?"
mount_or_abort
signal_child "$SREF" STOP; rm -f "$OUT/c.rc"
bg_cat c
sleep 3
t0=$(mono_ms); signal_child "$SREF" CONT; kill_server_9
wait_bg c 10 || bad "reader c" "not confirmed gone"
say "INFO  blocked request ended $(( $(cat "$OUT/c.t" 2>/dev/null || mono_ms) - t0 )) ms after the server died, rc=$(cat "$OUT/c.rc" 2>/dev/null): $(tr '\n' ' ' < "$OUT/c.out")"
release_mount "$MNT"; rc=$?
if [ "$rc" = 1 ]; then force_release_mount "$MNT"; rc=$?; fi
[ "$rc" = 0 ] || { say "ABORT: the stale mount could not be released safely (rc=$rc)"; exit 1; }
eq "stale mount removed" "$(mi_count "$MNT")" "0"
start_server && ok "server restarted" || { bad "server restarted"; exit 1; }

say "-- D. client leaves with fids open: the server must reclaim them"
mount_or_abort; exec 9< "$MNT/scratch"; exec 8< "$MNT/version"
# deliberate lazy detach of OUR mount while fids are open (same preflight as any umount)
force_release_mount "$MNT" || { say "ABORT: the detach was refused (see above)"; exec 9<&- 8<&-; exit 1; }
exec 9<&- 8<&-
sleep 1
say "INFO  server log tail: $(tail -n 3 "$OUT/server.log" | tr '\n' '|')"
if [ "$STUB_MODE" = 1 ]; then say "INFO  stub mode: there is no kernel connection to reclaim; the check is not applicable"
else eq "server closed the abandoned connection (last event)" "$(sed -E 's/^\[[0-9.]+\] //' "$OUT/server.log" | grep -E '^(admit|close) ' | tail -n 1 | cut -c1-5)" "close"; fi

say "-- E. orderly shutdown (SIGTERM) with an open fid"
mount_or_abort; exec 9< "$MNT/scratch"
signal_child "$SREF" TERM; wait_child_exit "$SREF" 5 || say "RESIDUE: the server ignored SIGTERM"
child_alive "$SREF" || { collect_child "$SPID"; SREF=""; SPID=""; }
force_release_mount "$MNT" || { say "ABORT: the detach was refused (see above)"; exec 9<&-; exit 1; }
exec 9<&-
grep -E "stopping|after shutdown" "$OUT/server.log" | tail -2 | sed 's/^/INFO  /' | tee -a "$OUT/results.txt"
fi
finish
