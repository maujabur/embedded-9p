#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# shellcheck disable=SC2089,SC2090
#
# Unit tests of the negative-test oracle (tests/lib_errno_oracle.sh) and of
# errno_probe. Unprivileged: no mount, no sudo, no network. The oracle is
# driven with a stub probe so that every way of "failing for the wrong reason"
# is shown to be rejected, including the six counterexamples reproduced in the
# independent review M002-R (coordination/audits/20261214-1645_codex_m002-review.md):
#   C1 observe + RESULT ok, C2 observe + ECONNRESET, C3 state reads that fail,
#   C4 abnormal exit status with a correct line, C5 short write reported as
#   an errno, C6 server evidence demanded but no log.
#
#   tests/test_errno_oracle.sh [path-to-errno_probe [path-to-errno_emit]]
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
REAL_PROBE=${1:-$ROOT/build/errno_probe}
[ -x "$REAL_PROBE" ] || { echo "errno_probe not built: $REAL_PROBE"; exit 2; }
EMIT=${2:-$(dirname "$REAL_PROBE")/errno_emit}
[ -x "$EMIT" ] || { echo "errno_emit not built: $EMIT"; exit 2; }
T=$(mktemp -d "${TMPDIR:-/tmp}/oracle.XXXXXX") || exit 2
trap 'rm -rf "$T"' EXIT
pass=0; fail=0; RES=""; MSG=""
ok()  { RES=ok; MSG=$1; }
bad() { RES=bad; MSG="$1 [$2]"; }
say() { :; }
# shellcheck source=tests/lib_errno_oracle.sh
. "$ROOT/tests/lib_errno_oracle.sh"

verdict() { # want(ok|bad) name regex
  if [ "$RES" = "$1" ] && { [ -z "$3" ] || [[ "$MSG" =~ $3 ]]; }; then
    pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  $2: wanted $1 /$3/ got $RES: $MSG"; fi
}
run() { RES=""; MSG=""; "$@" >/dev/null; }

STUBBIN=$T/stub
printf '#!/usr/bin/env bash\neval "$STUB"\n' > "$STUBBIN"; chmod +x "$STUBBIN"
PROBE=$STUBBIN
LOG=$T/server.log
printf '[1.000] admit  127.0.0.1:1\n' > "$LOG"
export LOG T
R1='echo "RESULT v1 status=err stage=open errno=ENOENT"; exit 1'
RW='echo "RESULT v1 status=err stage=write errno=EIO"; exit 1'
RERR() { echo "echo '[2.000]   127.0.0.1:1 T$1 -> Rerror \"$2\"' >> \"\$LOG\"; $3"; }

stub() { STUB=$1; export STUB; }

# ---- baseline: right stage, right errno
stub "$R1"; run expect_errno "ok" open ENOENT - x;                 verdict ok  "right stage and errno" ""
stub 'echo "RESULT v1 status=err stage=open errno=EACCES"; exit 1'
run expect_errno "w" open ENOENT - x;                              verdict bad "wrong errno" "got EACCES, want ENOENT"
stub 'echo "RESULT v1 status=err stage=read errno=ENOENT"; exit 1'
run expect_errno "w" open ENOENT - x;                              verdict bad "wrong stage" "stage 'read'"
stub 'echo "RESULT v1 status=ok"'
run expect_errno "w" open ENOENT - x;                              verdict bad "unexpected success" "SUCCEEDED"
stub 'echo "RESULT v1 status=err stage=open errno=ENOENT"; exit 0'
run expect_errno "w" open ENOENT - x;                              verdict bad "status/exit code disagree" "disagrees"

# ---- the six counterexamples from the review
stub 'echo "RESULT v1 status=ok"'
run observe_errno "c1" stat - x;                                        verdict bad "C1 observe accepted success" "SUCCEEDED"
stub 'echo "RESULT v1 status=err stage=stat errno=ECONNRESET"; exit 1'
run observe_errno "c2" stat - x;                                        verdict bad "C2 observe accepted a disconnect" "transport failure ECONNRESET"
stub "$R1"
STATE_PATHS="$T/missing1 $T/missing2" run expect_errno "c3" open ENOENT - x
verdict bad "C3 state reads that fail" "cannot read state"
stub 'echo "RESULT v1 status=err stage=open errno=ENOENT"; kill -SEGV $$'
run expect_errno "c4" open ENOENT - x;                             verdict bad "C4 abnormal status" "abnormally"
stub 'echo "RESULT v1 status=err stage=open errno=ENOENT"; exit 139'
run expect_errno "c4b" open ENOENT - x;                            verdict bad "C4b exit 139 with a correct line" "abnormally"
stub 'echo "RESULT v1 status=short stage=write wrote=1 want=2"; exit 3'
run expect_errno "c5" write EIO - x;                               verdict bad "C5 short write is not an errno" "short write"
stub "$RW"
( unset LOG; run expect_errno "c6" write EIO "118:Invalid argument" x; verdict bad "C6 evidence demanded without a log" "log required" )
LOG=$T/does-not-exist run expect_errno "c6b" write EIO "118:Invalid argument" x
verdict bad "C6b unreadable log" "log required"

# ---- probe output hygiene
stub 'echo "RESULT v1 status=err stage=open errno=ENOENT"; echo "RESULT v1 status=ok"; exit 1'
run expect_errno "w" open ENOENT - x;                              verdict bad "two RESULT lines" "2 lines"
stub 'echo noise; echo "RESULT v1 status=err stage=open errno=ENOENT"; exit 1'
run expect_errno "w" open ENOENT - x;                              verdict bad "extra output line" "2 lines"
stub 'echo usage >&2; exit 2'
run expect_errno "w" open ENOENT - x;                              verdict bad "usage error" "malformed"
stub 'echo "RESULT stage=open errno=ENOENT"; exit 1'
run expect_errno "w" open ENOENT - x;                              verdict bad "old format" "malformed"
stub 'sleep 5'
PROBE_TIMEOUT=1 run expect_errno "w" open ENOENT - x;              verdict bad "timeout" "TIMEOUT"
# a grandchild in its own session that holds the output open and outlives the
# probe's process group: the oracle must not wait for it (seen on CI, 30 s)
stub 'trap "" TERM; (trap "" TERM; exec setsid sleep 12) & sleep 12'
t0=$(date +%s); PROBE_TIMEOUT=1 run expect_errno "w" open ENOENT - x; t1=$(date +%s)
verdict bad "stubborn child is killed" "TIMEOUT"
[ $((t1 - t0)) -le 6 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  stubborn child not bounded: $((t1-t0)) s"; }
stub 'echo "RESULT v1 status=err stage=stat errno=ECONNRESET"; exit 1'
run expect_errno "w" stat EACCES - x;                              verdict bad "disconnect for the wrong errno" "transport failure"
run expect_errno "w" stat ECONNRESET - x;                          verdict ok  "disconnect, if that is the intent" ""

# ---- server evidence is windowed, typed and exact
stub "$RW"
run expect_errno "w" write EIO "118:Invalid argument" x;           verdict bad "no Rerror logged" "no 'T118"
stub "$(RERR 118 'Invalid argument' "$RW")"
run expect_errno "w" write EIO "118:Invalid argument" x;           verdict ok  "Rerror inside the window" ""
stub "$(RERR 112 'Invalid argument' "$RW")"
run expect_errno "w" write EIO "118:Invalid argument" x;           verdict bad "Rerror of another request type" "no 'T118"
stub "$(RERR 118 'other text' "$RW")"
run expect_errno "w" write EIO "118:Invalid argument" x;           verdict bad "different text" "no 'T118"
printf '[3.000]   127.0.0.1:1 T118 -> Rerror "Old"\n' >> "$LOG"
stub "$RW"
run expect_errno "w" write EIO "118:Old" x;                        verdict bad "old log line is not evidence" "no 'T118"
# a line written AFTER the probe returned (by a later check) is outside the window
alive_logs() { printf '[4.000]   127.0.0.1:1 T118 -> Rerror "Late"\n' >> "$LOG"; return 0; }
ALIVE=alive_logs run expect_errno "w" write EIO "118:Late" x;      verdict bad "log written after the probe" "no 'T118"
stub "$(RERR 118 'Other' "$RW")"
ALIVE=alive_logs run expect_errno "w" write EIO "118:Late" x;      verdict bad "late line beyond a non-empty window" "no 'T118"
stub "$(RERR 110 'permission denied' "$RW")"
run expect_errno "w" write EIO "*:permission denied" x;            verdict ok  "any request type" ""
stub "$RW"
run expect_errno "w" write EIO "*:permission denied" x;            verdict bad "any type still needs the line" "no 'T"
run expect_errno "w" write EIO "bogus" x;                          verdict bad "malformed spec" "bad RERROR spec"

# ---- continuity: same connection, session alive, state intact, nothing created
stub "$R1"
alive_closes() { printf '[5.000] close  127.0.0.1:1 (peer left)\n' >> "$LOG"; return 0; }
ALIVE=alive_closes run expect_errno "w" open ENOENT - x;           verdict bad "connection closed after the probe" "connection changed"
dead() { return 1; }
ALIVE=dead run expect_errno "w" open ENOENT - x;                   verdict bad "dead before" "precondition"
n=0; alive_flip() { n=$((n+1)); [ $n -le 1 ]; }
ALIVE=alive_flip run expect_errno "w" open ENOENT - x;             verdict bad "dead after" "no longer works"
alive() { return 0; }
ALIVE=alive run expect_errno "w" open ENOENT - x;                  verdict ok  "alive throughout" ""
echo AAAA > "$T/f"
stub 'echo BBBB > "$T/f"; echo "RESULT v1 status=err stage=open errno=ENOENT"; exit 1'
STATE_PATHS="$T/f" run expect_errno "w" open ENOENT - x;           verdict bad "same size, other content" "changed"
echo AAAA > "$T/f"
stub 'echo AAAAAA > "$T/f"; echo "RESULT v1 status=err stage=open errno=ENOENT"; exit 1'
STATE_PATHS="$T/f" run expect_errno "w" open ENOENT - x;           verdict bad "size changed" "changed"
echo AAAA > "$T/f"; stub "$R1"
STATE_PATHS="$T/f" run expect_errno "w" open ENOENT - x;           verdict ok  "state kept" ""
# post-read failure: the file vanishes during the probe
stub 'rm -f "$T/f"; echo "RESULT v1 status=err stage=open errno=ENOENT"; exit 1'
echo AAAA > "$T/f"
STATE_PATHS="$T/f" run expect_errno "w" open ENOENT - x;           verdict bad "state unreadable afterwards" "after the refusal"
# a refused creation must leave nothing behind
stub 'echo made > "$T/newfile"; echo "RESULT v1 status=err stage=open errno=EACCES"; exit 1'
PROBE=$STUBBIN ABSENT_PATHS="$T/newfile" run expect_errno "w" open EACCES - x
verdict bad "refused create left a file" "should not exist"

# observe: free errno, still strict about everything else
stub "$(RERR 110 'protocol botch' 'echo "RESULT v1 status=err stage=stat errno=EIO"; exit 1')"
run observe_errno "o" stat "110:protocol botch" x;                  verdict ok  "observe records" "OBSERVED.*errno=EIO"
stub 'echo "RESULT v1 status=err stage=stat errno=EIO"; exit 1'
run observe_errno "o" stat "110:protocol botch" x;                  verdict bad "observe needs the evidence" "no 'T110"
stub 'sleep 5'
PROBE_TIMEOUT=1 run observe_errno "o" stat - x;                          verdict bad "observe rejects a timeout" "TIMEOUT"
ALIVE=dead run observe_errno "o" stat - x;                               verdict bad "observe needs a live session" "precondition"

# ---- M002-D R2: stage, local failures, exclusive grammars, privileged guard
stub 'echo "RESULT v1 status=err stage=open errno=EMFILE"; exit 1'
run observe_errno "d1" open - x;                                    verdict bad "observe: EMFILE is a local failure" "local/resource failure EMFILE"
stub 'echo "RESULT v1 status=err stage=opendir errno=EIO"; exit 1'
run observe_errno "d2" stat - x;                                    verdict bad "observe: wrong stage" "stage 'opendir'"
stub 'echo "RESULT v1 status=err stage=stat errno=E999"; exit 1'
run observe_errno "d3" stat - x;                                    verdict ok  "observe: an unknown real errno is recorded" "OBSERVED.*E999"
stub 'echo "RESULT v1 status=err stage=truncate errno=EIO"; exit 1'
run observe_errno "d4" truncate - x;                                verdict ok  "observe: exact stage and any application errno" ""
run observe_errno "d5" stat - x;                                    verdict bad "observe: stage truncate is not stat" "stage 'truncate'"
stub 'echo "RESULT v1 status=err stage=open errno=ENOMEM"; exit 1'
run expect_errno "d6" open ENOENT - x;                              verdict bad "expect: ENOMEM is local" "local/resource"
run expect_errno "d6b" open ENOMEM - x;                             verdict ok  "expect: asked for exactly that" ""
stub 'echo "RESULT v1 status=err stage=write errno=EIO wrote=1 want=2"; exit 1'
run expect_errno "d7" write EIO - x;                                verdict bad "err line with byte counts" "malformed"
stub 'echo "RESULT v1 status=short stage=write errno=EIO wrote=1 want=2"; exit 3'
run expect_errno "d8" write EIO - x;                                verdict bad "short line with an errno" "malformed"
stub 'echo "RESULT v1 status=err stage=write"; exit 1'
run expect_errno "d9" write EIO - x;                                verdict bad "err without errno" "malformed"
# a privileged probe is refused without a guard, and with a guard that says no
stub "$R1"
PROBE_PREFIX="env" run expect_errno "g1" open ENOENT - x;             verdict bad "privileged probe without a guard" "PROBE_GUARD"
guard_no() { GUARD_WHY="digest changed"; return 1; }
guard_yes() { return 0; }
PROBE_PREFIX=env PROBE_GUARD=guard_no run expect_errno "g2" open ENOENT - x; verdict bad "guard refuses" "digest changed"
PROBE_PREFIX=env PROBE_GUARD=guard_yes run expect_errno "g3" open ENOENT - x; verdict ok "guard approves" ""
guard_args() { [ "$*" = "x" ]; }
PROBE_PREFIX=env PROBE_GUARD=guard_args run expect_errno "g4" open ENOENT - y; verdict bad "guard sees the exact arguments" "refused by the probe guard"
PROBE_PREFIX=env PROBE_GUARD=guard_args run expect_errno "g5" open ENOENT - x; verdict ok "same arguments approved" ""

# ---- M002-E R2: local/resource failures through the REAL emitter -> oracle.
# errno_emit calls errno_probe.c's own fail(); the line it prints is what the
# oracle receives. A name missing from the emitter's table would be printed as
# E<number> and would not be recognised as local (ENFILE=E23, EFAULT=E14,
# ENOBUFS=E105 on Linux).
PROBE=$EMIT; unset STUB; ALIVE=""
for en in EMFILE ENFILE ENOMEM EINTR EAGAIN ENOBUFS EFAULT; do
  line=$("$EMIT" open "$en"); lrc=$?
  [ "$line" = "RESULT v1 status=err stage=open errno=$en" ] && [ "$lrc" = 1 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  emitter prints '$line' (rc=$lrc) for $en"; }
  run observe_errno "m$en" open - open "$en";                         verdict bad "emitter->oracle observe: $en is local" "local/resource failure $en"
  run expect_errno "x$en" open ENOENT - open "$en";                   verdict bad "emitter->oracle expect: $en is local" "local/resource failure $en"
  run expect_errno "w$en" open "$en" - open "$en";                    verdict ok  "emitter->oracle: $en when asked for exactly" ""
done
run observe_errno "e1" open - open ECONNRESET;                        verdict bad "emitter->oracle: ECONNRESET is transport" "transport failure ECONNRESET"
run observe_errno "e2" open - open 999;                               verdict ok  "emitter->oracle: unknown errno stays observable" "OBSERVED.*errno=E999"
run observe_errno "e3" open - open ENOENT;                            verdict ok  "emitter->oracle: a server-class errno is recorded" "OBSERVED.*errno=ENOENT"
# every name the oracle calls local must come out of the emitter as that name
for en in $(sed -n 's/^  case \$1 in \(.*\)) return 0;; esac$/\1/p' "$ROOT/tests/lib_errno_oracle.sh" | head -n1 | tr '|' ' '); do
  line=$("$EMIT" open "$en"); [ "$line" = "RESULT v1 status=err stage=open errno=$en" ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  oracle's local name $en is not emitted by name: $line"; }
done

# ---- M002-G: separate verdicts, zero-byte returns, diagnostics kept on failure
PROBE=$STUBBIN; LOG=$T/server.log; ALIVE=""; unset STATE_PATHS ABSENT_PATHS SAFE
printf '[1.000] admit  127.0.0.1:1\n' > "$LOG"
SHORT0='echo "RESULT v1 status=short stage=write wrote=0 want=2"; exit 3'
# the server refused as expected (Rerror with correlation fields), the client saw zero bytes
RERR_IDS() { echo "echo '[2.000]   127.0.0.1:1 T118 -> Rerror \"Invalid argument\" [tag=77 fid=3 off=0 count=2]' >> \"\$LOG\"; $1"; }
stub "$(RERR_IDS "$SHORT0")"
run expect_errno "z1" write EIO "118:Invalid argument" x
verdict bad "zero-byte return for a positive request is not a refusal" "client=FAIL protocol=PASS state=PASS.*short write"
run observe_errno "z2" write "118:Invalid argument" x
verdict bad "observe: zero bytes is not recorded as an answer either" "client=FAIL protocol=PASS state=PASS"
stub "$SHORT0"
run expect_errno "z3" write EIO - x
verdict bad "zero bytes with no server evidence demanded" "client=FAIL protocol=n/a state=PASS"
# the client failure no longer hides the protocol and state verdicts
echo AAAA > "$T/f"
stub 'echo BBBB > "$T/f"; echo "RESULT v1 status=short stage=write wrote=0 want=2"; exit 3'
STATE_PATHS="$T/f" run expect_errno "z4" write EIO "118:Invalid argument" x
verdict bad "short write AND changed state AND no Rerror: all three reported" "client=FAIL protocol=FAIL state=FAIL.*short write.*no 'T118.*changed"
echo AAAA > "$T/f"
stub "$(RERR_IDS "$SHORT0")"
dead_after() { [ ! -e "$T/probe-ran" ]; }
stub "$(RERR_IDS "echo ran > \"\$T/probe-ran\"; $SHORT0")"; rm -f "$T/probe-ran"
ALIVE=dead_after run expect_errno "z5" write EIO "118:Invalid argument" x
verdict bad "short write on a session that then died: client and state both fail" "client=FAIL protocol=PASS state=FAIL.*no longer works"
rm -f "$T/probe-ran"
# SAFE: when ownership is in doubt the mount is not touched again. Since M002-I
# SAFE is consulted before the precondition checks and right before the probe, so
# these cases lose trust only AFTER the probe (four successful consultations).
n=0; counting_alive() { n=$((n + 1)); return 0; }
sn=0; late_unsafe() { sn=$((sn + 1)); if [ "$sn" -le 4 ]; then return 0; fi; SAFE_WHY="mount no longer ours"; return 1; }
stub "$(RERR_IDS "$SHORT0")"
sn=0; SAFE=late_unsafe ALIVE=counting_alive run expect_errno "z6" write EIO "118:Invalid argument" x
verdict bad "unsafe: state checks skipped and reported" "client=FAIL protocol=PASS state=SKIPPED.*mount no longer ours"
[ "$n" = 1 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  SAFE=unsafe still touched the mount ($n ALIVE calls, want 1)"; }
stub "$R1"; n=0; sn=0
SAFE=late_unsafe ALIVE=counting_alive run expect_errno "z7" open ENOENT - x
verdict bad "a correct refusal still fails when the mount cannot be verified" "client=PASS protocol=n/a state=SKIPPED"
safe_ok() { return 0; }
SAFE=safe_ok run expect_errno "z8" open ENOENT - x;           verdict ok "SAFE passes: unchanged result" "client=PASS protocol=n/a state=PASS"

# diagnostics are persisted, with the window and without payload
DIAG_DIR=$T/diag; mkdir -p "$DIAG_DIR"
stub "$(RERR_IDS "echo 'DIAG v1 step=open ret=3 errno=-' >> \"\$E9P_PROBE_DIAG\"; echo 'DIAG v1 step=write ret=0 errno=- want=2' >> \"\$E9P_PROBE_DIAG\"; echo 'DIAG v1 step=close ret=0 errno=-' >> \"\$E9P_PROBE_DIAG\"; $SHORT0")"
run expect_errno "case one" write EIO "118:Invalid argument" open /m/led wronly,trunc SECRETDATA
verdict bad "case recorded despite the failure" "client=FAIL"
REC=$(ls "$DIAG_DIR"/001-*.txt 2>/dev/null | head -n1)
[ -n "$REC" ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  no diagnostic record written"; REC=/dev/null; }
rec_has() { grep -qF -- "$2" "$REC" && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  record lacks: $1 ($2)"; }; }
rec_has "probe args are recorded" "probe args: open /m/led wronly,trunc <data 10 bytes>"
rec_has "probe status" "probe rc:   3"
rec_has "write return recorded separately" "DIAG v1 step=write ret=0 errno=- want=2"
rec_has "close recorded separately" "DIAG v1 step=close ret=0 errno=-"
rec_has "server line with tag/fid/offset/count" "T118 -> Rerror \"Invalid argument\" [tag=77 fid=3 off=0 count=2]"
rec_has "three verdicts" "verdicts:   client=FAIL protocol=PASS state=PASS"
grep -q SECRETDATA "$REC" && { fail=$((fail+1)); echo "FAIL  payload leaked into the record"; } || pass=$((pass+1))
# a privileged probe gets no diagnostic environment
stub 'echo "${E9P_PROBE_DIAG:-unset}" > "$T/envseen"; echo "RESULT v1 status=err stage=open errno=ENOENT"; exit 1'
PROBE_PREFIX=env PROBE_GUARD=guard_yes run expect_errno "priv" open ENOENT - x
[ "$(cat "$T/envseen")" = unset ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  privileged probe received E9P_PROBE_DIAG"; }
unset DIAG_DIR

# the real probe: wseq records every call separately
PROBE=$REAL_PROBE; unset STUB
DG=$T/dg.txt; : > "$DG"
E9P_PROBE_DIAG=$DG "$REAL_PROBE" wseq /dev/full wronly - hello fsync > "$T/o.txt"; wrc=$?
[ "$wrc" = 1 ] && [ "$(cat "$T/o.txt")" = "RESULT v1 status=err stage=write errno=ENOSPC" ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  wseq /dev/full: rc=$wrc $(cat "$T/o.txt")"; }
for want_line in "DIAG v1 step=open ret=" "DIAG v1 step=write ret=-1 errno=ENOSPC want=5" "DIAG v1 step=fstat ret=0 errno=-" "DIAG v1 step=fsync ret=-1 errno=EINVAL" "DIAG v1 step=close ret=0 errno=-"; do
  grep -qF -- "$want_line" "$DG" && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  wseq diag lacks '$want_line': $(tr '\n' '|' < "$DG")"; }
done
grep -q hello "$DG" && { fail=$((fail+1)); echo "FAIL  wseq diag leaked the payload"; } || pass=$((pass+1))
[ "$(wc -l < "$DG")" = 5 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  wseq diag line count"; }
# without the variable nothing is written and the RESULT is the same
out=$("$REAL_PROBE" wseq /dev/full wronly - hello); [ "$out" = "RESULT v1 status=err stage=write errno=ENOSPC" ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  wseq without diag: $out"; }
# a deferred-error probe: ok write, failing fsync on a device that accepts the write
: > "$DG"; E9P_PROBE_DIAG=$DG "$REAL_PROBE" wseq /dev/null wronly - hello fsync > "$T/o.txt"; wrc=$?
grep -qF "step=write ret=5 errno=- want=5" "$DG" && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  wseq /dev/null write: $(tr '\n' '|' < "$DG")"; }
# usage errors: nothing is attempted, and no RESULT line
for bad_args in "wseq $T/f wronly - ''" "wseq $T/f wronly - @0" "wseq $T/f wronly - @70000" "wseq $T/f wronly x hi" "wseq $T/f wronly -1 hi" "wseq $T/f nonsense - hi" "wseq $T/f wronly - hi flush"; do
  out=$(eval "\"$REAL_PROBE\" $bad_args" 2>/dev/null); wrc=$?
  [ "$wrc" = 2 ] && [ -z "$out" ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  wseq usage '$bad_args': rc=$wrc out='$out'"; }
done
# offset write lands where asked
rm -f "$T/w.bin"; : > "$T/w.bin"
"$REAL_PROBE" wseq "$T/w.bin" wronly 100 @10 > "$T/o.txt"; [ "$(cat "$T/o.txt")" = "RESULT v1 status=ok" ] && [ "$(wc -c < "$T/w.bin")" = 110 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  wseq offset write"; }
# the existing ops record the close result separately too
: > "$DG"; E9P_PROBE_DIAG=$DG "$REAL_PROBE" open "$T/w.bin" wronly hi > /dev/null
grep -qF "step=write ret=2 errno=- want=2" "$DG" && grep -qF "step=close ret=0" "$DG" && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  open diag: $(tr '\n' '|' < "$DG")"; }
: > "$DG"; E9P_PROBE_DIAG=$DG "$REAL_PROBE" pwrite "$T/w.bin" 0 7 > /dev/null
grep -qF "step=pwrite ret=7 errno=- off=0 want=7" "$DG" && grep -qF "step=close ret=0" "$DG" && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  pwrite diag: $(tr '\n' '|' < "$DG")"; }
# end to end: real probe + oracle + record on /dev/full
DIAG_DIR=$T/diag2; mkdir -p "$DIAG_DIR"; unset LOG
RES=""; PROBE=$REAL_PROBE expect_errno "devfull" write ENOSPC - wseq /dev/full wronly - hello fsync >/dev/null
verdict ok "oracle + wseq: a refusal that reached the client" "client=PASS protocol=n/a state=PASS"
grep -qF "step=fsync ret=-1 errno=EINVAL" "$DIAG_DIR"/*devfull*.txt && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  end-to-end record lacks the fsync step"; }
unset DIAG_DIR

# ---- the real probe on a scratch directory
PROBE=$REAL_PROBE; unset STUB LOG ALIVE
D=$T/d; mkdir "$D"; echo hi > "$D/file"; mkdir "$D/sub"
probe_is() { local want=$1 out rc; shift
  out=$("$REAL_PROBE" "$@" 2>&1); rc=$?
  if [[ "$out" =~ $want ]]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  probe $*: got '$out' rc=$rc want /$want/"; fi; }
probe_is '^RESULT v1 status=err stage=stat errno=ENOENT$'   stat "$D/missing"
probe_is '^RESULT v1 status=err stage=chdir errno=ENOTDIR$' chdir "$D/file"
probe_is '^RESULT v1 status=err stage=open errno=EISDIR$'   open "$D/sub" wronly
probe_is '^RESULT v1 status=err stage=mkdir errno=EEXIST$'  mkdir "$D/sub"
probe_is '^RESULT v1 status=err stage=open errno=ENOENT$'   open "$D/nodir/x" wronly,creat
probe_is '^RESULT v1 status=ok$'                            open "$D/new" wronly,creat,trunc "data"
probe_is '^RESULT v1 status=ok$'                            read "$D/new"
probe_is '^RESULT v1 status=ok$'                            pwrite "$D/new" 100 10
probe_is '^RESULT v1 status=ok$'                            opendir "$D"
probe_is '^RESULT v1 status=ok$'                            truncate "$D/new" 5
probe_is '^RESULT v1 status=err stage=truncate errno=ENOENT$' truncate "$D/none" 5
probe_is '^RESULT v1 status=err stage=unlink errno=ENOENT$' unlink "$D/zzz"
[ "$(wc -c < "$D/new")" = 5 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  pwrite/truncate size"; }
"$REAL_PROBE" bogus x >/dev/null 2>&1; [ $? = 2 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  usage exit"; }
"$REAL_PROBE" open "$D/file" nonsense >/dev/null 2>&1; [ $? = 2 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  bad flags exit"; }
# the real probe through the real oracle, end to end
RES=""; PROBE=$REAL_PROBE STATE_PATHS="$D/file" ABSENT_PATHS="$D/nodir" expect_errno "real" stat ENOENT - stat "$D/missing" >/dev/null
verdict ok "oracle + real probe" ""
RES=""; PROBE=$REAL_PROBE expect_errno "real" open ENOENT - open "$D/file" rdonly >/dev/null
verdict bad "oracle + real probe, success is not a refusal" "SUCCEEDED"

echo "test_errno_oracle: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
