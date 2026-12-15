#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# End-to-end, UNPRIVILEGED simulation of the privileged scripts (M002-D).
# The real scripts run to completion with E9P_TEST_STUBS=1: "sudo" is
# tests/stub_sudo.sh (it only edits a fake mountinfo and creates/removes
# directories under the test's own temp dir), the mount point is a plain
# directory, and the server is the real synthetic server on a free port.
# Phase bodies that need a real 9p mount are skipped (E9P_STUB_SKIP_BODY=1);
# the mount life cycle, the whole recovery phase (A-E), the admission flow and
# every abort/cleanup path are executed for real.
#
#   tests/test_script_e2e.sh BUILD_DIR   (BUILD_DIR has e9p_synth_server and errno_probe)
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:?usage: test_script_e2e.sh BUILD_DIR}
[ -x "$BUILD/e9p_synth_server" ] && [ -x "$BUILD/errno_probe" ] || { echo "SKIP: $BUILD lacks e9p_synth_server/errno_probe"; exit 0; }
T=$(mktemp -d "${TMPDIR:-/tmp}/e2e.XXXXXX") || exit 2
kill_holders() { local p; [ -f "$T/holders" ] && while read -r p; do kill "$p" 2>/dev/null; done < "$T/holders"; : > "$T/holders"; }
trap 'kill_holders; rm -rf "${T:?}"' EXIT
pass=0; fail=0
t_ok()  { pass=$((pass+1)); }
t_bad() { fail=$((fail+1)); echo "FAIL  $1"; }
want()  { if [ "$2" = "$3" ]; then t_ok; else t_bad "$1: got '$2' want '$3'"; fi; }
has()   { if grep -qF -- "$2" <<<"$3"; then t_ok; else t_bad "$1: output lacks '$2'"; fi; }
hasnt() { if grep -qF -- "$2" <<<"$3"; then t_bad "$1: output has '$2'"; else t_ok; fi; }

export E9P_TEST_STUBS=1 E9P_STUB_PREBUILT=$BUILD ALLOW_DIRTY=1 E9P_STUB_SKIP_BODY=1
export SUDO=$ROOT/tests/stub_sudo.sh MOUNTINFO=$T/mountinfo STUB_LOG=$T/sudo.log STUB_NEXT_ID=$T/nextid
export MNT=$T/mnt M1=$T/mnt M2=$T/mnt2 STUB_HOLDER_PIDS=$T/holders
free_port() { local p; for _ in $(seq 50); do p=$((20000 + RANDOM % 20000)); ss -ltn | grep -q ":$p " || { echo "$p"; return; }; done; }
reset_world() {
  kill_holders; rm -rf "${T:?}/mnt" "${T:?}/mnt2" "${T:?}/out"; mkdir -p "$T/mnt"
  printf 'embedded-9p synth 0\n' > "$T/mnt/version"; : > "$T/mnt/scratch"
  chmod 644 "$MOUNTINFO" 2>/dev/null; echo 100 > "$STUB_NEXT_ID"; : > "$MOUNTINFO"; : > "$STUB_LOG"
  unset FK_MODE FK_HOOK_AT FK_HOOK E9P_STUB_WIRE STUB_MOUNT_FAIL STUB_MOUNT_TWICE STUB_UMOUNT_FAIL STUB_UMOUNT_ALWAYS_FAIL STUB_DESCENDANT STUB_REFUSE_MNT STUB_REFUSE_PORT STUB_HOLD_PORT
  PORT=$(free_port); export PORT
}
calls() { grep -c -- "$1" "$STUB_LOG"; }
server_gone() { ! ss -ltnpH "sport = :$PORT" 2>/dev/null | grep -q .; }
SMOKE=$ROOT/tests/mount_smoke.sh; ADM=$ROOT/tests/mount_admission.sh
run() { OUT=$T/out; export OUT; OUTTXT=$("$@" 2>&1); RC=$?; }

# ---- 1. functional life cycle: mount, x20 remount cycles, clean finish
reset_world
run "$SMOKE" -p functional
want "functional (body skipped): exit 0" "$RC" 0
has "functional" "RESULT:" "$OUTTXT"; has "functional" "20 mount/read/umount cycles" "$OUTTXT"
hasnt "functional" "FAIL" "$OUTTXT"; hasnt "functional" "RESIDUE" "$OUTTXT"
has "functional announces stub mode" "STUB MODE" "$OUTTXT"
want "functional: 22 mounts (initial + one per cycle + the first re-mount)" "$(calls ' mount -t')" 21
want "functional: every mount unmounted" "$(calls '^umount ')" 21
want "functional: mountinfo empty at the end" "$(wc -l < "$MOUNTINFO")" 0
want "functional: two separate modprobe calls" "$(calls modprobe)" 2
want "functional: no mkdir/rmdir for an existing mount point" "$(( $(calls mkdir) + $(calls rmdir) ))" 0
server_gone && t_ok || t_bad "functional: the server is still listening"
ls "$T"/out/results.txt >/dev/null 2>&1 && t_ok || t_bad "functional: results not preserved"

# ---- 2. length and m002 phases (bodies skipped)
for ph in length m002 wdiag; do
  reset_world; run "$SMOKE" -p $ph
  want "$ph (body skipped): exit 0" "$RC" 0
  want "$ph: mountinfo empty" "$(wc -l < "$MOUNTINFO")" 0
  want "$ph: one mount, one umount" "$(calls ' mount -t')/$(calls '^umount ')" "1/1"
  server_gone && t_ok || t_bad "$ph: server still listening"
done

# ---- 3. the whole recovery phase A-E (the transition that used to abort)
reset_world
run "$SMOKE" -p recovery
want "recovery A-E: exit 0" "$RC" 0
for k in "A. server SIGKILL" "B. server frozen" "C. server frozen, then killed" "D. client leaves" "E. orderly shutdown"; do has "recovery $k" "$k" "$OUTTXT"; done
has "recovery: server restarted twice" "PASS  server restarted" "$OUTTXT"
hasnt "recovery" "ABORT" "$OUTTXT"; hasnt "recovery" "RESIDUE" "$OUTTXT"
want "recovery: mountinfo empty" "$(wc -l < "$MOUNTINFO")" 0
want "recovery: mounts == umounts" "$(calls ' mount -t')" "$(calls '^umount ')"
server_gone && t_ok || t_bad "recovery: server still listening"
# no reader of ours remains: nothing below this shell holds the fake mount files open
sleep 0.3; [ -z "$(pgrep -f "cat $T/mnt/version" 2>/dev/null)" ] && t_ok || t_bad "recovery: a reader process remains"

# ---- 3b. M002-G/M002-I: the wdiag body, run to the end with a TEST DOUBLE of the
# kernel client (tests/fake_kernel_probe.sh: it appends the server-log lines a real
# exchange would leave and emulates the refusals; accepted writes are really done
# by the real probe on the plain directory). No real mount: this exercises the
# script's gates, preparation, controls, correlation, abort and cleanup paths.
PB=$T/prebuilt; mkdir -p "$PB"; cp "$BUILD/e9p_synth_server" "$PB/"; cp "$ROOT/tests/fake_kernel_probe.sh" "$PB/errno_probe"
export FK_REAL=$BUILD/errno_probe FK_CALLS=$T/calls
wd_world() { # fresh world for the fake kernel
  reset_world; : > "$FK_CALLS"; rm -f "$FK_CALLS.ids"
  mkdir -p "$T/mnt/gpio"; echo 0 > "$T/mnt/gpio/led"
  unset FK_MODE FK_HOOK_AT FK_HOOK
  export FK_LOG=$T/out/server.log E9P_STUB_WIRE="127.0.0.1:40000 8192 4096 4096"
}
wd_run() { E9P_STUB_PREBUILT=$PB E9P_STUB_SKIP_BODY=0 run "$SMOKE" -p wdiag; }
wseqs() { grep -c '^wseq' "$FK_CALLS"; }

wd_world; wd_run
want "wdiag (fake kernel): exit 0" "$RC" 0
has "wdiag: ran its body" "== write diagnostics" "$OUTTXT"
has "wdiag: the configuration gate passed first" "gate passed: client_requested_msize=8192 server_max_msize=4096" "$OUTTXT"
has "wdiag: four controls" "PASS  scratch 4072 bytes at offset 0 + fsync" "$OUTTXT"
has "wdiag: refusals judged on all four verdicts" "client=PASS protocol=PASS state=PASS evidence=OK" "$OUTTXT"
has "wdiag: every case passed (mount, 4 controls, 6 refusals)" "RESULT: 11 passed, 0 failed" "$OUTTXT"
hasnt "wdiag" "ABORT" "$OUTTXT"; hasnt "wdiag" "RESIDUE" "$OUTTXT"
want "wdiag: one record per case (4 controls + 6 refusals)" "$(ls "$T"/out/diag/*.txt 2>/dev/null | wc -l)" 10
want "wdiag: exactly ten diagnostic writes" "$(wseqs)" 10
want "wdiag: mountinfo empty" "$(wc -l < "$MOUNTINFO")" 0
server_gone && t_ok || t_bad "wdiag: server still listening"
grep -q 'step=write ret=2 errno=- want=2' "$T"/out/diag/*.txt && t_ok || t_bad "wdiag: no record carries the write return"
grep -q 'step=fsync ret=0' "$T"/out/diag/*.txt && t_ok || t_bad "wdiag: no record carries the fsync result"
grep -q 'step=write ret=-1 errno=EIO want=2' "$T"/out/diag/*.txt && t_ok || t_bad "wdiag: no refusal record"
grep -lE 'wire:       seg1: fid=[0-9]+ off=0 count=4072 ok rcount=4072' "$T"/out/diag/*.txt >/dev/null && t_ok || t_bad "wdiag: no record carries the wire correlation"
grep -qE 'data 4096 bytes' "$T"/out/diag/*.txt && grep -qE 'data 4072 bytes' "$T"/out/diag/*.txt && t_ok || t_bad "wdiag: effective sizes not recorded"

# A phenomenon of M002-F A: the client got zero bytes; it must stay a FAILURE, body continues
wd_world; export FK_MODE=zero; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "wdiag zero-byte refusals must fail the run"
has "wdiag zero: the controls still pass" "PASS  scratch 4072 bytes at offset 0" "$OUTTXT"
has "wdiag zero: client fails, protocol passes" "client=FAIL protocol=PASS state=PASS evidence=OK" "$OUTTXT"
want "wdiag zero: all ten writes were made" "$(wseqs)" 10
hasnt "wdiag zero" "RESIDUE" "$OUTTXT"
unset FK_MODE

# H1: initial descendant (the audit's first counterexample): NOT ONE diagnostic write
wd_world; export STUB_DESCENDANT=1; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "H1 descendant at start must not exit 0"
has "H1 initial: says why" "trust in the mount was lost before the preparation" "$OUTTXT"
want "H1 initial: no diagnostic write at all" "$(wseqs)" 0
want "H1 initial: scratch untouched (empty)" "$(wc -c < "$T/mnt/scratch" | tr -d ' ')" 0
want "H1 initial: led untouched" "$(cat "$T/mnt/gpio/led")" 0
want "H1 initial: no umount of a mount with a descendant" "$(calls '^umount ')" 0
unset STUB_DESCENDANT
# H1: a descendant appears in the middle (the audit's second counterexample: 4 probes ran after it)
for at in 1 3 6 10; do
  wd_world; export FK_HOOK_AT=$at FK_HOOK='echo "99 29 0:99 / $MNT/sub rw - tmpfs t rw" >> "$MOUNTINFO"'; wd_run
  [ "$RC" != 0 ] && t_ok || t_bad "H1 late descendant at write $at must not exit 0"
  has "H1 late@$at" "ABORT" "$OUTTXT"
  want "H1 late@$at: not one probe after the loss" "$(wseqs)" "$at"
  want "H1 late@$at: no umount issued" "$(calls '^umount ')" 0
done
# identity changed under us, a stacked mount at the same point, an unreadable table
wd_world; export FK_HOOK_AT=4 FK_HOOK='sed -i "s/^[0-9]* /7777 /" "$MOUNTINFO"'; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "H1 identity change must not exit 0"
want "H1 identity change: nothing after write 4" "$(wseqs)" 4
has "H1 identity change: the reason" "no longer ours" "$OUTTXT"
wd_world; export FK_HOOK_AT=5 FK_HOOK='echo "98 29 0:98 / $MNT rw - 9p x rw" >> "$MOUNTINFO"'; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "H1 stacked mount must not exit 0"
want "H1 stacked mount: nothing after write 5" "$(wseqs)" 5
if [ "$(id -u)" != 0 ]; then
  wd_world; export FK_HOOK_AT=7 FK_HOOK='chmod 000 "$MOUNTINFO"'; wd_run
  [ "$RC" != 0 ] && t_ok || t_bad "H1 unreadable table must not exit 0"
  want "H1 unreadable table: nothing after write 7" "$(wseqs)" 7
  has "H1 unreadable table: the reason" "unreadable" "$OUTTXT"
  chmod 644 "$MOUNTINFO"
fi
unset FK_HOOK_AT FK_HOOK

# H2/H3: a control that does nothing (the audit's second counterexample) stops the body at the first control
wd_world; export FK_MODE=noop; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "H3 no-op controls must not exit 0"
has "H3 noop: inconclusive" "INCONCLUSIVE" "$OUTTXT"
hasnt "H3 noop: no control passes" "PASS  led '1'" "$OUTTXT"
want "H3 noop: the body stopped at the first control" "$(wseqs)" 1
want "H3 noop: the record of the failed control is kept" "$(ls "$T"/out/diag/*.txt 2>/dev/null | wc -l)" 1
hasnt "H3 noop" "RESIDUE" "$OUTTXT"
wd_world; export FK_MODE=nodiag; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "H2 a probe without DIAG must not exit 0"
has "H2 nodiag: inconclusive and stopped" "INCONCLUSIVE" "$OUTTXT"
want "H2 nodiag: stopped at the first control" "$(wseqs)" 1
unset FK_MODE

# ---- M002-K: J1 (records are mandatory), J2 (contradictory replies), J3 (reply types)
# J1: the evidence directory disappears, is replaced, or a record vanishes: never a positive result
wd_world; export FK_HOOK_AT=1 FK_HOOK='mv "$OUT/diag" "$OUT/away"'; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "J1 evidence directory moved away: the run must not exit 0"
has "J1 moved: inconclusive" "INCONCLUSIVE" "$OUTTXT"
hasnt "J1 moved: no global success line" "RESULT: 11 passed, 0 failed" "$OUTTXT"
want "J1 moved: the body stopped at the first case" "$(wseqs)" 1
hasnt "J1 moved" "RESIDUE" "$OUTTXT"
wd_world; export FK_HOOK_AT=1 FK_HOOK='mv "$OUT/diag" "$OUT/away"; mkdir "$OUT/diag"'; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "J1 evidence directory replaced: must not exit 0"
has "J1 replaced: inconclusive (identity changed)" "INCONCLUSIVE" "$OUTTXT"
want "J1 replaced: stopped at the first case" "$(wseqs)" 1
wd_world; export FK_HOOK_AT=3 FK_HOOK='chmod 555 "$OUT/diag"'; wd_run
if [ "$(id -u)" != 0 ]; then
  [ "$RC" != 0 ] && t_ok || t_bad "J1 unwritable evidence directory: must not exit 0"
  want "J1 unwritable: stopped at the case whose record failed" "$(wseqs)" 3
  chmod 755 "$T/out/diag"
fi
wd_world; export FK_HOOK_AT=10 FK_HOOK='rm -f "$OUT"/diag/003-*'; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "J1 a record vanished before the end: must not exit 0"
hasnt "J1 vanished: no global success line" "RESULT: 11 passed, 0 failed" "$OUTTXT"
has "J1 vanished: the final verification says why" "records" "$OUTTXT"
want "J1 vanished: all ten writes had been made" "$(wseqs)" 10
# J2: Rerror first, then an Rwrite for the rest of the same write
wd_world; export FK_MODE=contradict; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "J2 contradictory replies must not exit 0"
hasnt "J2: no global success line" "RESULT: 11 passed, 0 failed" "$OUTTXT"
has "J2: the contradiction is named" "after a refusal" "$OUTTXT"
unset FK_MODE
# J3: an Rread answering a Twrite
wd_world; export FK_MODE=rread; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "J3 Rread to a Twrite must not exit 0"
hasnt "J3: no control passes" "PASS  led '1'" "$OUTTXT"
want "J3: the body stopped at the first control" "$(wseqs)" 1
unset FK_MODE FK_HOOK_AT FK_HOOK

# ---- M002-M: L1 (record composition), L2 (final integrity), state change
# L2: the record changes in the last call, after the case was recorded; the final check
# must compare against what was written, not only count and markers
for how in 'cp "$OUT"/diag/002-* "$OUT"/diag/001-*' "sed -i '/DIAG v1 step=/d' \"\$OUT\"/diag/001-*" 'head -c 80 "$OUT"/diag/001-* > "$OUT/t80"; cat "$OUT/t80" > "$(ls "$OUT"/diag/001-*)"' "sed -i 's/^probe rc:   0/probe rc:   1/' \"\$OUT\"/diag/001-*" 'rm -f "$OUT"/diag/001-*' 'mv "$OUT"/diag/001-* "$OUT/x"; cp "$OUT"/diag/002-* "$(dirname "$OUT"/diag/002-*)/001-swapped.txt"'; do
  wd_world; export FK_HOOK_AT=10 FK_HOOK=$how; wd_run
  [ "$RC" != 0 ] && t_ok || t_bad "L2 [$how]: the run must not exit 0"
  hasnt "L2 [$how]: no 'ten complete records verified'" "ten complete records verified" "$OUTTXT"
  hasnt "L2 [$how]: no global success line" "RESULT: 11 passed, 0 failed" "$OUTTXT"
  has "L2 [$how]: the final check says why" "the evidence is not complete at the end" "$OUTTXT"
done
unset FK_HOOK_AT FK_HOOK
# L1: the last formatter consumes its input and fails (the auditor's injection)
wd_world; sed() { if [[ $# == 1 && $1 == 's/^/  /' ]]; then cat >/dev/null; return 1; fi; command sed "$@"; }; export -f sed
wd_run; export -nf sed; unset -f sed
[ "$RC" != 0 ] && t_ok || t_bad "L1 failed formatter: the run must not exit 0"
has "L1 failed formatter: inconclusive" "INCONCLUSIVE" "$OUTTXT"
hasnt "L1 failed formatter: no global success line" "RESULT: 11 passed, 0 failed" "$OUTTXT"
want "L1 failed formatter: the body stopped at the first case" "$(wseqs)" 1
want "L1 failed formatter: no half-written record is left" "$(ls -A "$T"/out/diag 2>/dev/null | wc -l | tr -d ' ')" 0
# state changed by the fifth call (the first LED refusal): the body stops before the next preparation, evidence kept
wd_world; export FK_HOOK_AT=5 FK_HOOK='echo 1 > "$MNT/gpio/led"'; wd_run
[ "$RC" != 0 ] && t_ok || t_bad "state changed by a refused write: the run must not exit 0"
want "state change: not one diagnostic write after it" "$(wseqs)" 5
has "state change: reported as structural" "structural failure" "$OUTTXT"
want "state change: the five records, including the one that shows it, are kept" "$(ls "$T"/out/diag/*.txt 2>/dev/null | wc -l | tr -d ' ')" 5
grep -q 'state of .* changed by a refused operation\|state=FAIL' "$T"/out/diag/005-*.txt && t_ok || t_bad "state change: the record of case 5 does not show it"
unset FK_HOOK_AT FK_HOOK

# H4: configuration other than the one of M002-F A stops the run before anything
for cfg in "SERVER_ARGS=--conns 4 --waiting 1 --grace-ms 3000" "SERVER_ARGS=--msize 8192 --conns 1 --waiting 1" "SERVER_ARGS=--msize 4096 --conns 2 --waiting 1" "MSIZE=4096" "EXPECT_NEGOTIATED=8192"; do
  wd_world; ( export "${cfg?}"; E9P_STUB_PREBUILT=$PB E9P_STUB_SKIP_BODY=0 run "$SMOKE" -p wdiag; echo "$RC" > "$T/rc"; printf '%s' "$OUTTXT" > "$T/outtxt" )
  RC=$(cat "$T/rc"); OUTTXT=$(cat "$T/outtxt")
  want "H4 '$cfg': exit 1" "$RC" 1
  has "H4 '$cfg': says it is not the historical setup" "ABORT: phase wdiag:" "$OUTTXT"
  want "H4 '$cfg': nothing touched (no sudo call)" "$(wc -l < "$STUB_LOG")" 0
  want "H4 '$cfg': no diagnostic write" "$(wseqs)" 0
done
wd_world; ( OUT=$T/out; E9P_STUB_PREBUILT=$PB E9P_STUB_SKIP_BODY=0 "$SMOKE" -p wdiag -o cache=loose > "$T/outtxt" 2>&1; echo $? > "$T/rc" )
want "H4 -o extra options: exit 1" "$(cat "$T/rc")" 1
# the wire does not show 8192 -> 4096: no diagnostic write, and the mount is released
for w in "127.0.0.1:40000 8192 8192 8192" "127.0.0.1:40000 8192 4096 8192" "127.0.0.1:40000 4096 4096 4096"; do
  wd_world; export E9P_STUB_WIRE=$w; wd_run
  [ "$RC" != 0 ] && t_ok || t_bad "H4 wire '$w' must not exit 0"
  has "H4 wire '$w': stopped by the gate" "ABORT: phase wdiag:" "$OUTTXT"
  want "H4 wire '$w': no diagnostic write" "$(wseqs)" 0
  want "H4 wire '$w': the mount was released" "$(calls ' mount -t')/$(calls '^umount ')" "1/1"
done
unset E9P_STUB_WIRE

# ---- 4. cleanup failure turns a passing run into a failure
reset_world; export STUB_UMOUNT_ALWAYS_FAIL=1
run "$SMOKE" -p length
[ "$RC" != 0 ] && t_ok || t_bad "residue after a passing body must not exit 0"
has "residue" "RESIDUE" "$OUTTXT"
has "residue is reported as a failure" "FAIL  cleanup" "$OUTTXT"
want "residue: the mount is still in mountinfo (not blindly detached)" "$(wc -l < "$MOUNTINFO")" 1
unset STUB_UMOUNT_ALWAYS_FAIL

# ---- 5. a mount below ours: no umount of any kind
reset_world; export STUB_DESCENDANT=1
run "$SMOKE" -p length
[ "$RC" != 0 ] && t_ok || t_bad "descendant mount: must not exit 0"
has "descendant" "mounts exist below" "$OUTTXT"
want "descendant: no umount issued" "$(calls '^umount ')" 0
unset STUB_DESCENDANT

# ---- 6. aborts for every phase before anything is touched
for ph in functional recovery length m002 wdiag; do
  reset_world; echo "50 29 0:50 / $MNT rw - 9p 127.0.0.1 rw" > "$MOUNTINFO"
  run "$SMOKE" -p $ph
  want "abort $ph: busy mount point" "$RC" 1
  want "abort $ph: no stub call" "$(wc -l < "$STUB_LOG")" 0
  want "abort $ph: foreign mount untouched" "$(wc -l < "$MOUNTINFO")" 1
  # the fake table must stay a regular file (the library refuses anything else); unreadable = mode 000
  reset_world; chmod 000 "$MOUNTINFO"
  run "$SMOKE" -p $ph
  want "abort $ph: unreadable mountinfo" "$RC" 1
  has "abort $ph: says why" "cannot read" "$OUTTXT"
  want "abort $ph: no stub call (unreadable)" "$(wc -l < "$STUB_LOG")" 0
done

# ---- 7. a failing mount: nothing acquired, nothing unmounted, exit != 0
reset_world; export STUB_MOUNT_FAIL=1
run "$SMOKE" -p length
[ "$RC" != 0 ] && t_ok || t_bad "failed mount must not exit 0"
want "failed mount: no umount" "$(calls '^umount ')" 0
unset STUB_MOUNT_FAIL

# ---- 8. SIGTERM in the middle of the recovery phase: teardown still runs
reset_world
OUT=$T/out; export OUT
"$SMOKE" -p recovery > "$T/sig.txt" 2>&1 &
SP=$!
for _ in $(seq 100); do grep -q "== disconnect and recovery" "$T/sig.txt" 2>/dev/null && break; sleep 0.1; done
sleep 1; kill -TERM "$SP"; { wait "$SP"; } 2>/dev/null
want "SIGTERM: mountinfo empty afterwards" "$(wc -l < "$MOUNTINFO")" 0
server_gone && t_ok || t_bad "SIGTERM: server still listening"
want "SIGTERM: mounts released" "$(calls ' mount -t')" "$(calls '^umount ')"

# ---- 9. admission flow end to end (second mount refused by the real server)
reset_world; export STUB_REFUSE_MNT=$M2 STUB_REFUSE_PORT=$PORT STUB_HOLD_PORT=$PORT
run "$ADM"
want "admission: exit 0" "$RC" 0
has "admission" "RESULT:" "$OUTTXT"; hasnt "admission" "FAIL" "$OUTTXT"
has "admission: grace expiry attributed" "server refused exactly one connection for grace expiry" "$OUTTXT"
[ -d "$M2" ] && t_bad "admission: the directory we created (M2) was not removed" || t_ok
want "admission: mountinfo empty" "$(wc -l < "$MOUNTINFO")" 0
server_gone && t_ok || t_bad "admission: server still listening"
# the refusal must be real: if the second mount SUCCEEDS the test fails and both are cleaned
reset_world; export STUB_HOLD_PORT=$PORT
run "$ADM"
[ "$RC" != 0 ] && t_ok || t_bad "admission with a second mount that works must fail"
has "admission failure is reported" "FAIL" "$OUTTXT"
want "admission failure: both mounts cleaned up" "$(wc -l < "$MOUNTINFO")" 0
reset_world; echo "50 29 0:50 / $M2 rw - 9p 127.0.0.1 rw" > "$MOUNTINFO"
run "$ADM"
want "admission abort: second point busy" "$RC" 1
want "admission abort: no stub call" "$(wc -l < "$STUB_LOG")" 0

kill_holders
echo "test_script_e2e: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
