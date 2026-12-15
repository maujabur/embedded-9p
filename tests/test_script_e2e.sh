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
  unset STUB_MOUNT_FAIL STUB_MOUNT_TWICE STUB_UMOUNT_FAIL STUB_UMOUNT_ALWAYS_FAIL STUB_DESCENDANT STUB_REFUSE_MNT STUB_REFUSE_PORT STUB_HOLD_PORT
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

# ---- 3b. M002-G: the wdiag body runs to the end on a plain directory (no kernel
# client, so no case can be refused: every refusal case must FAIL, each with its
# own record and the three verdicts apart; the controls must pass)
reset_world; mkdir -p "$T/mnt/gpio"; echo 0 > "$T/mnt/gpio/led"
E9P_STUB_SKIP_BODY=0 run "$SMOKE" -p wdiag
[ "$RC" != 0 ] && t_ok || t_bad "wdiag on a plain directory: refusals cannot happen, the run must fail"
has "wdiag: ran its body" "== write diagnostics" "$OUTTXT"
has "wdiag: controls pass" "PASS  scratch 4072 bytes at offset 0 + fsync" "$OUTTXT"
has "wdiag: a write that succeeded is not a refusal" "client=FAIL protocol=FAIL state=PASS" "$OUTTXT"
has "wdiag: the client verdict says why" "the operation SUCCEEDED" "$OUTTXT"
want "wdiag: one record per case (4 controls + 6 refusals)" "$(ls "$T"/out/diag/*.txt 2>/dev/null | wc -l)" 10
hasnt "wdiag" "RESIDUE" "$OUTTXT"
want "wdiag: mountinfo empty" "$(wc -l < "$MOUNTINFO")" 0
server_gone && t_ok || t_bad "wdiag: server still listening"
grep -q 'step=write ret=2 errno=- want=2' "$T"/out/diag/*.txt && t_ok || t_bad "wdiag: no record carries the write return"
grep -q 'step=close ret=0' "$T"/out/diag/*.txt && t_ok || t_bad "wdiag: no record carries the close result"
grep -q 'step=fsync ret=0' "$T"/out/diag/*.txt && t_ok || t_bad "wdiag: no record carries the fsync result"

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
