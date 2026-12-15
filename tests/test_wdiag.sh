#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# shellcheck disable=SC2034,SC2016,SC2218  # SC2218: the tests define && remove a "sed" shadow function
#
# Regression tests for M002-I: the five findings (H1-H5) of the independent
# audit of M002-G/H (coordination/audits/20261215-1612_codex_m002h-wdiag.md).
# Unprivileged: no mount, no sudo, no network. Each counterexample the audit
# reproduced is reproduced here (names start with the finding) and must now be
# rejected; each has a positive twin so that the rejection is not an artefact.
#
#   H1  a write after the safety condition was lost
#   H2  evidence missing, reused from another case, or incomplete
#   H3  controls that wrote nothing; a log line that was not this exchange
#   H4  configuration other than the one of M002-F A
#   H5  offset not representable in off_t; isolated close error
#
#   tests/test_wdiag.sh BUILD_DIR   (errno_probe, errno_probe_closefail)
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:?usage: test_wdiag.sh BUILD_DIR}
REAL=$BUILD/errno_probe; CF=$BUILD/errno_probe_closefail; FK=$ROOT/tests/fake_kernel_probe.sh
[ -x "$REAL" ] && [ -x "$CF" ] || { echo "errno_probe/errno_probe_closefail not built in $BUILD"; exit 2; }
T=$(mktemp -d "${TMPDIR:-/tmp}/wdiag.XXXXXX") || exit 2
trap 'rm -rf "${T:?}"' EXIT
pass=0; fail=0; RES=""; MSG=""
ok()  { RES=ok; MSG=$1; }
bad() { RES=bad; MSG="$1 [$2]"; }
say() { :; }
HOOK_N=0; HOOK_MSG=""
stop_hook() { HOOK_N=$((HOOK_N + 1)); HOOK_MSG=$1; }
# shellcheck source=tests/lib_errno_oracle.sh
. "$ROOT/tests/lib_errno_oracle.sh"
. "$ROOT/tests/lib_msize.sh"
. "$ROOT/tests/lib_wdiag.sh"
ORACLE_ABORT_HOOK=stop_hook

t_ok()  { pass=$((pass+1)); }
t_bad() { fail=$((fail+1)); echo "FAIL  $1"; }
verdict() { # want(ok|bad) name regex
  if [ "$RES" = "$1" ] && { [ -z "$3" ] || [[ "$MSG" =~ $3 ]]; }; then t_ok
  else t_bad "$2: wanted $1 /$3/ got $RES: $MSG"; fi
}
want() { if [ "$2" = "$3" ]; then t_ok; else t_bad "$1: got '$2' want '$3'"; fi; }
run() { RES=""; MSG=""; HOOK_N=0; HOOK_MSG=""; TRUST_LOST=0; EVIDENCE_BROKEN=0; "$@" >/dev/null; }

PEER=127.0.0.1:40000
LOG=$T/server.log; export LOG
M=$T/m                       # the plain directory that plays the mount
export FK_REAL=$REAL FK_LOG=$LOG FK_CALLS=$T/calls
unset FK_MODE FK_HOOK_AT FK_HOOK
SESSION_PEER=$PEER; WIRE_IOUNIT=4072
head -c 16384 /dev/urandom > "$T/ref"; REF_SHA=$(sha256sum "$T/ref" | cut -d' ' -f1)
world() { # fresh mount directory, log, call list
  rm -rf "$M" "$FK_CALLS" "$FK_CALLS.ids"; mkdir -p "$M/gpio"; echo 0 > "$M/gpio/led"; cp "$T/ref" "$M/scratch"
  printf '[1.000] admit  %s\n[1.001]   %s Tversion msize=8192 -> Rversion msize=4096\n' "$PEER" "$PEER" > "$LOG"
  : > "$FK_CALLS"; DIAG_DIR=$T/diag; rm -rf "$DIAG_DIR"; mkdir -p "$DIAG_DIR"; oracle_records_reset
  unset FK_MODE FK_HOOK_AT FK_HOOK
}
PROBE=$FK; ALIVE=""; SAFE=""; STATE_PATHS=""; ABSENT_PATHS=""
ctl_scratch() { # DESC OFF LEN CHAR [fsync]
  local d=$1 off=$2 len=$3 ch=$4 sync=${5:-}
  CTL_PRE=(chk_file "$M/scratch" 16384 "$REF_SHA")
  CTL_POST=(chk_file "$M/scratch" 16384 "$(overlay_sha "$T/ref" "$off" "$len" "$ch")")
  STATE_PATHS="$M/scratch" expect_write_ok "$d" wseq "$M/scratch" wronly "$off" "@$len:$ch" $sync
}
refuse_scratch() { # DESC OFF LEN [fsync]
  CTL_PRE=(chk_file "$M/scratch" 16384 "$REF_SHA"); CTL_POST=(chk_file "$M/scratch" 16384 "$REF_SHA")
  STATE_PATHS="$M/scratch" expect_errno "$1" pwrite ENOSPC "118:No space left on device" wseq "$M/scratch" wronly "$2" "@$3" ${4:-}
}
refuse_led() { # DESC DATA
  CTL_PRE=(chk_content "$M/gpio/led" 0); CTL_POST=(chk_content "$M/gpio/led" 0)
  STATE_PATHS="$M/gpio/led" expect_errno "$1" write EIO "118:Invalid argument" wseq "$M/gpio/led" wronly,trunc - "$2"
}

# ================== harness sanity: the faithful fake kernel passes everything
# The pair h0/h0b must not depend on the random reference (audit M002-L): the 1-byte
# control writes a letter chosen to DIFFER from the reference byte, so the scratch
# is always changed and the second control, which assumes the untouched reference,
# is always refused at its precondition. Proven for references that start with A,
# with B (the audit's two cases) and for the random one.
use_ref() { cp "$1" "$T/ref"; REF_SHA=$(sha256sum "$T/ref" | cut -d' ' -f1); }
cp "$T/ref" "$T/ref.random"
for first in A B random; do
  case $first in
    random) use_ref "$T/ref.random";;
    *) { printf '%s' "$first"; head -c 16383 /dev/zero; } > "$T/ref.$first"; use_ref "$T/ref.$first";;
  esac
  world; F1=$(pick_fill "$T/ref" 0 1 "")
  run ctl_scratch "h0 control 1 byte ($first)" 0 1 "$F1"
  verdict ok "harness ($first): a faithful control passes with all four verdicts (fill $F1)" "client=PASS protocol=PASS state=PASS evidence=OK"
  run ctl_scratch "h0b control 4072 + fsync ($first)" 0 4072 C fsync
  verdict bad "harness ($first): the second control starts from the first one's leftovers" "precondition"
done
use_ref "$T/ref.random"
# the letter that used to be fixed really can equal the reference: then nothing changes (this is why it was fragile)
world; use_ref "$T/ref.A"; world
want "harness: with a reference starting with A the old fixed fill A changes nothing" "$(overlay_sha "$T/ref" 0 1 A)" "$REF_SHA"
want "harness: pick_fill never returns the reference letter" "$(pick_fill "$T/ref" 0 1 "")" "B"
use_ref "$T/ref.random"
world; run ctl_scratch "h0c control 4072" 0 4072 B; verdict ok "harness: 4072 bytes, one segment" "seg1: fid=[0-9]+ off=0 count=4072 ok rcount=4072"
world; run ctl_scratch "h0d control 4096 (4072 + 24)" 0 4096 D
verdict ok "H3 fragmentation: 4072 + 24 accepted as two contiguous segments" "seg1: fid=[0-9]+ off=0 count=4072 ok rcount=4072; seg2: fid=[0-9]+ off=4072 count=24 ok rcount=24"
world; run refuse_scratch "h0e refusal" 16384 4096
verdict ok "harness: a faithful refusal passes" "client=PASS protocol=PASS state=PASS evidence=OK"
world; run refuse_led "h0f refusal" $'2\n'
verdict ok "harness: LED refusal" "client=PASS protocol=PASS state=PASS evidence=OK"
want "harness: no stop requested for good runs" "$HOOK_N" 0

# ================== H3 counterexamples
# (2) "control" that prints RESULT ok and writes nothing: no DIAG, no T118
world; export FK_MODE=noop
run ctl_scratch "H3 noop control" 0 4072 B
verdict bad "H3: a wrapper that only prints RESULT ok is not a control" "INCONCLUSIVE.*no DIAG record.*protocol=FAIL.*state=FAIL"
want "H3: the evidence flag is raised" "$EVIDENCE_BROKEN" 1
want "H3: the body is told to stop" "$HOOK_N" 1
want "H3: scratch untouched by the no-op" "$(sha256sum "$M/scratch" | cut -d' ' -f1)" "$REF_SHA"
# the same, but the probe leaves a COMPLETE and coherent DIAG: the missing wire exchange and the unchanged data still fail it
world; export FK_MODE=nodiag; run ctl_scratch "H3 nodiag control" 0 4072 B
verdict bad "H3: a control without a DIAG record is inconclusive" "INCONCLUSIVE"
unset FK_MODE
# a control whose data did not change what it should
world; CTL_PRE=(chk_file "$M/scratch" 16384 "$REF_SHA"); CTL_POST=(chk_file "$M/scratch" 16384 "$REF_SHA")
STATE_PATHS="$M/scratch" run expect_write_ok "H3 data not written" wseq "$M/scratch" wronly 0 @10:E
verdict bad "H3: the expected content is checked, not only the exit status" "state=FAIL.*expected data"
world; CTL_PRE=(chk_file "$M/scratch" 16384 0000); STATE_PATHS="$M/scratch" run expect_write_ok "H3 wrong start" wseq "$M/scratch" wronly 0 @10:E
verdict bad "H3: a control starting from an unverified state does not run" "precondition.*expected size=16384"
want "H3: ... and the probe never ran" "$(grep -c '^wseq' "$FK_CALLS")" 0
# (3) forged: ONE unrelated T118 Rerror line and a probe that prints ENOSPC
world; export FK_MODE=forged
run refuse_scratch "H3 forged refusal" 16384 4096
verdict bad "H3: a stray Rerror line is not the exchange of this write" "INCONCLUSIVE.*protocol=FAIL"
unset FK_MODE
# the same stray line with a COMPLETE DIAG record: the protocol verdict alone rejects it
export STUB_DIAG=$'DIAG v1 step=open ret=3 errno=-\nDIAG v1 step=pwrite ret=-1 errno=ENOSPC off=16384 want=4096\nDIAG v1 step=fstat ret=0 errno=-\nDIAG v1 step=close ret=0 errno=-'
export STUB_OUT="RESULT v1 status=err stage=pwrite errno=ENOSPC" STUB_RC=1
export STUB_LOGADD="[1.500]   $PEER T118 -> Rerror \"No space left on device\" [tag=7 fid=9 off=0 count=99]"
STUBBIN=$T/stub; printf '#!/usr/bin/env bash\n[ -n "$STUB_DIAG" ] && printf "%%s\\n" "$STUB_DIAG" >> "$E9P_PROBE_DIAG"\n[ -n "$STUB_LOGADD" ] && printf "%%s\\n" "$STUB_LOGADD" >> "$LOG"\necho "$STUB_OUT"; exit "$STUB_RC"\n' > "$STUBBIN"; chmod +x "$STUBBIN"
world; PROBE=$STUBBIN run refuse_scratch "H3 forged line, complete DIAG" 16384 4096
verdict bad "H3: the audit's counterexample (tag=7 fid=9 off=0 count=99) is rejected" "client=PASS protocol=FAIL state=PASS evidence=OK.*did not open"
unset STUB_LOGADD
# the A phenomenon: zero bytes with a genuine server refusal stays a client failure
world; export FK_MODE=zero; run refuse_scratch "H3 zero-byte write" 16384 4096
verdict bad "H3: zero bytes + Rerror in the log: client FAIL, protocol PASS" "client=FAIL protocol=PASS state=PASS evidence=OK.*short write"
want "H3: a client failure of one case does not stop the body" "$HOOK_N" 0
unset FK_MODE

# wire_check on hand-made windows. Peer P, one open of fid 100, then the lines given.
OPEN="[1.100]   $PEER T112 -> R113 (24 bytes) [tag=3 fid=100]"
W() { # TYPE RESP IDS [PEER]
  printf '[1.2]   %s T%s -> %s %s\n' "${4:-$PEER}" "$1" "$2" "$3"; }
wire() { # NAME want(ok|bad|amb) regex EXPECT OFF LEN  (window on stdin, after the open line)
  local name=$1 w=$2 re=$3 ex=$4 off=$5 len=$6 n
  { printf '[1.0] admit  %s\n' "$PEER"; echo "$OPEN"; cat; } > "$LOG"
  n=$(wc -l < "$LOG")
  wire_check 1 "$n" "$ex" "$off" "$len"; case $? in 0) r=ok; WIRE_WHY="";; 2) r=amb;; *) r=bad;; esac
  if [ "$r" = "$w" ] && { [ -z "$re" ] || [[ "$WIRE_WHY" =~ $re ]]; }; then t_ok; else t_bad "wire $name: wanted $w /$re/ got $r: $WIRE_WHY"; fi
}
# (the window starts at line 2, so the admit line is outside it)
ERR='Rerror "No space left on device"'; RW='R119 (11 bytes)'
# without a known session peer, two connections inside one window are still ambiguous
unset SESSION_PEER
wire "two connections in one window (peer unknown)" bad "more than one connection" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 118 "$ERR" "[tag=10 fid=100 off=20456 count=24]" "127.0.0.1:40001")
SESSION_PEER=$PEER
wire "refusal as expected" ok "" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]")
wire "wrong offset" bad "first Twrite at offset 16384, the probe asked for 0" "118:No space left on device" 0 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]")
wire "fid not opened by this probe" bad "did not open" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=101 off=16384 count=4072]")
wire "fid clunked before the write (reused number)" bad "did not open" "118:No space left on device" 16384 4096 < <({ W 120 'R121 (7 bytes)' "[tag=8 fid=100]"; W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; })
wire "a second open of the same fid number in the window is ambiguous" amb "more than one open" "118:No space left on device" 16384 4096 < <({ W 112 'R113 (24 bytes)' "[tag=4 fid=100]"; W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; })
wire "another connection in the window" bad "more than one connection|connection" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]" "127.0.0.1:40001")
wire "a connection event inside the window" bad "unrecognised line" "118:No space left on device" 16384 4096 < <({ echo "[1.3] close  $PEER (peer left)"; W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; })
wire "refusal of fewer bytes than min(len, iounit) is ambiguous" amb "unusual segmentation" "118:No space left on device" 16384 4000 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=99]")
wire "count above the iounit" bad "outside 1..4072" "118:No space left on device" 16384 5000 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=5000]")
wire "NOTAG on a Twrite" bad "NOTAG" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=65535 fid=100 off=16384 count=4072]")
wire "Twrite line without ids" bad "lacks tag" "118:No space left on device" 16384 4096 < <(printf '[1.2]   %s T118 -> %s\n' "$PEER" "$ERR")
wire "other text" bad "says \"Invalid argument\"" "118:No space left on device" 16384 4096 < <(W 118 'Rerror "Invalid argument"' "[tag=9 fid=100 off=16384 count=4072]")
wire "first segment accepted when a refusal was due" bad "not refused" "118:No space left on device" 16384 4096 < <(W 118 "$RW" "[tag=9 fid=100 off=16384 count=4072 rcount=4072]")
wire "a second segment after the refusal is recorded" ok "" "118:No space left on device" 16384 4096 < <({ W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 118 "$ERR" "[tag=10 fid=100 off=20456 count=24]"; })
wire "non-contiguous second segment" bad "not contiguous" "118:No space left on device" 16384 4096 < <({ W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 118 "$ERR" "[tag=10 fid=100 off=20000 count=24]"; })
wire "accept: 4072 + 24" ok "" accept 0 4096 < <({ W 118 "$RW" "[tag=9 fid=100 off=0 count=4072 rcount=4072]"; W 118 "$RW" "[tag=10 fid=100 off=4072 count=24 rcount=24]"; })
wire "accept: only 4072 of 4096 reached the server" bad "accepted 4072 of 4096" accept 0 4096 < <({ W 118 "$RW" "[tag=9 fid=100 off=0 count=4072 rcount=4072]"; })
wire "accept: rcount differs from count" bad "rcount=4000" accept 0 4072 < <({ W 118 "$RW" "[tag=9 fid=100 off=0 count=4072 rcount=4000]"; })
wire "accept: a refused segment" bad "was refused" accept 0 4072 < <({ W 118 "$ERR" "[tag=9 fid=100 off=0 count=4072]"; })
wire "accept: more bytes than were written" bad "carry 4172" accept 0 4096 < <({ W 118 "$RW" "[tag=9 fid=100 off=0 count=4072 rcount=4072]"; W 118 "$RW" "[tag=10 fid=100 off=4072 count=100 rcount=100]"; })
# J2: a refusal followed by contradictory replies to the SAME write
wire "J2 Rerror then Rwrite for the rest (the audit's counterexample)" bad "accepted \(Rwrite\) after a refusal" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 118 "$RW" "[tag=11 fid=100 off=20456 count=24 rcount=24]")
wire "J2 Rerror then another error text" bad "divergent errors" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 118 'Rerror "permission denied"' "[tag=10 fid=100 off=20456 count=24]")
wire "J2 two refusals alike are tolerated" ok "" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 118 "$ERR" "[tag=9 fid=100 off=20456 count=24]")
wire "J2 clunk and reopen of the same fid number between fragments is ambiguous" amb "more than one open" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 120 'R121 (7 bytes)' "[tag=8 fid=100]"; W 112 'R113 (24 bytes)' "[tag=4 fid=100]"; W 118 "$ERR" "[tag=10 fid=100 off=20456 count=24]")
wire "J2 the second fragment moves to another open fid is ambiguous" amb "more than one open|different fids" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 112 'R113 (24 bytes)' "[tag=4 fid=101]"; W 118 "$ERR" "[tag=10 fid=101 off=20456 count=24]")
wire "J2 accept: the second fragment on another fid is ambiguous" amb "more than one open|different fids" accept 0 4096 < <(W 118 "$RW" "[tag=9 fid=100 off=0 count=4072 rcount=4072]"; W 112 'R113 (24 bytes)' "[tag=4 fid=101]"; W 118 "$RW" "[tag=10 fid=101 off=4072 count=24 rcount=24]")
wire "J2 accept: a clunk between the fragments" bad "already clunked" accept 0 4096 < <(W 118 "$RW" "[tag=9 fid=100 off=0 count=4072 rcount=4072]"; W 120 'R121 (7 bytes)' "[tag=8 fid=100]"; W 118 "$RW" "[tag=10 fid=100 off=4072 count=24 rcount=24]")
wire "J2 accept: tags reused across sequential fragments are fine" ok "" accept 0 4096 < <(W 118 "$RW" "[tag=9 fid=100 off=0 count=4072 rcount=4072]"; W 118 "$RW" "[tag=9 fid=100 off=4072 count=24 rcount=24]")
wire "J2 a refusal for a different connection's peer after the first" bad "not the connection of the mount" "118:No space left on device" 16384 4096 < <(W 118 "$ERR" "[tag=9 fid=100 off=16384 count=4072]"; W 118 "$ERR" "[tag=9 fid=100 off=20456 count=24]" 127.0.0.1:40009)
# J3: reply types
wire "J3 Rread (R117) to a Twrite" bad "T118 was answered with R117" accept 0 1 < <(W 118 'R117 (11 bytes)' "[tag=9 fid=100 off=0 count=1 rcount=1]")
wire "J3 Ropen (R113) to a Twrite" bad "T118 was answered with R113" accept 0 1 < <(W 118 'R113 (11 bytes)' "[tag=9 fid=100 off=0 count=1 rcount=1]")
wire "J3 Rclunk (R121) to a Topen" bad "T112 was answered with R121" accept 0 1 < <(printf '[1.1]   %s T112 -> R121 (7 bytes) [tag=3 fid=102]\n' "$PEER"; W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]")
wire "J3 an intermediate Tstat answered with Rread" bad "T124 was answered with R117" accept 0 1 < <(W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]"; W 124 'R117 (50 bytes)' "[tag=12 fid=100]")
wire "J3 an intermediate Twalk answered with Ropen" bad "T110 was answered with R113" accept 0 1 < <(W 110 'R113 (24 bytes)' "[tag=2 fid=1]"; W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]")
wire "J3 the clunk answered with Rwrite" bad "T120 was answered with R119" accept 0 1 < <(W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]"; W 120 'R119 (7 bytes)' "[tag=12 fid=100]")
wire "J3 an unknown request type" bad "T99 was answered|which is not its reply" accept 0 1 < <(W 99 'R100 (7 bytes)' "[tag=2 fid=1]"; W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]")
wire "J3 an Rwrite of the wrong size" bad "Rwrite of 12 bytes" accept 0 1 < <(W 118 'R119 (12 bytes)' "[tag=9 fid=100 off=0 count=1 rcount=1]")
wire "J3 an Rwrite without rcount" bad "rcount=<none>" accept 0 1 < <(W 118 "$RW" "[tag=9 fid=100 off=0 count=1]")
wire "J3 the intermediate walk and stat with the right replies are fine" ok "" accept 0 1 < <(W 110 'R111 (13 bytes)' "[tag=2 fid=1]"; W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]"; W 124 'R125 (50 bytes)' "[tag=12 fid=100]"; W 120 'R121 (7 bytes)' "[tag=13 fid=100]")
wire "J3 Tread with its Rread alongside a good write is not an error" ok "" accept 0 1 < <(W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]"; W 116 'R117 (20 bytes)' "[tag=12 fid=100 off=0 count=10 rcount=10]")
wire "empty window after the open" bad "no Twrite" accept 0 1 < <(printf '')
# the open itself refused, or no open in the window at all
{ printf '[1.0] admit  %s\n' "$PEER"; W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]"; } > "$LOG"
wire_check 1 2 accept 0 1 && t_bad "wire: no open in the window must fail" || { [[ $WIRE_WHY == *"did not open"* ]] && t_ok || t_bad "wire: no-open reason: $WIRE_WHY"; }
# without WIRE_IOUNIT the check fails closed
( unset WIRE_IOUNIT; printf '[1.0] admit  %s\n%s\n' "$PEER" "$OPEN" > "$LOG"; wire_check 1 2 accept 0 1 ) && t_bad "wire: missing WIRE_IOUNIT must fail closed" || t_ok
# SESSION_PEER: the window's connection must be the one that negotiated
{ printf '[1.0] admit  %s\n' "$PEER"; echo "$OPEN"; W 118 "$RW" "[tag=9 fid=100 off=0 count=1 rcount=1]"; } > "$LOG"
SESSION_PEER=127.0.0.1:55555 wire_check 1 3 accept 0 1 && t_bad "wire: a connection other than the mount's was accepted" || { [[ $WIRE_WHY == *"not the connection of the mount"* ]] && t_ok || t_bad "wire: peer reason: $WIRE_WHY"; }
wire_check 1 3 accept 0 1 && t_ok || t_bad "wire: the mount's own connection is accepted: $WIRE_WHY"
SESSION_PEER=$PEER

# ================== H1: trust must hold before, during and after
# SAFE is "the file $UNTRUSTED does not exist"; the double (or a hook) creates it.
export UNTRUSTED=$T/untrusted
safe_flag() { if [ -e "$UNTRUSTED" ]; then SAFE_WHY="the mount at $M is no longer ours"; return 1; fi; return 0; }
lose() { : > "$UNTRUSTED"; }
nprobes() { grep -c '^wseq' "$FK_CALLS"; }
unsafe_now() { SAFE_WHY="the mount at $M is no longer ours"; return 1; }
world; PROBE=$FK SAFE=unsafe_now run ctl_scratch "H1 initial loss, control" 0 1 A
verdict bad "H1: with no trust nothing is run (control)" "trust in the mount was lost.*nothing was done"
want "H1: no probe ran" "$(nprobes)" 0
want "H1: the body is stopped by the hook" "$HOOK_N" 1
want "H1: TRUST_LOST" "$TRUST_LOST" 1
world; SAFE=unsafe_now run refuse_scratch "H1 initial loss, refusal" 16384 4096
verdict bad "H1: with no trust nothing is run (refusal)" "trust in the mount was lost.*nothing was done"
want "H1: no probe ran (refusal)" "$(nprobes)" 0
want "H1: no probe, no log line, scratch intact" "$(sha256sum "$M/scratch" | cut -d' ' -f1)" "$REF_SHA"
cnt_alive=0; counting_alive() { cnt_alive=$((cnt_alive + 1)); return 0; }
world; cnt_alive=0; ALIVE=counting_alive SAFE=unsafe_now run refuse_led "H1 ALIVE not consulted" $'2\n'
want "H1: not even the session probe (ALIVE) touches a mount in doubt" "$cnt_alive" 0
# the session check succeeds but changes the trust signal (audit M002-J): the NEXT group does not run
flip_alive() { lose; return 0; }
rm -f "$UNTRUSTED"; world; ALIVE=flip_alive SAFE=safe_flag run refuse_scratch "H1 ALIVE flips trust" 16384 4096
verdict bad "H1: trust re-checked after the session check" "trust in the mount was lost.*nothing further"
want "H1: ... no precondition read and no probe" "$(nprobes)" 0
want "H1: ... the hook fired" "$HOOK_N" 1
ALIVE=""
# the precondition check itself changes it
flip_pre() { lose; return 0; }
rm -f "$UNTRUSTED"; world
CTL_PRE=(flip_pre); STATE_PATHS="$M/scratch" SAFE=safe_flag run expect_errno "H1 CTL_PRE flips trust" pwrite ENOSPC "118:No space left on device" wseq "$M/scratch" wronly 16384 @1
verdict bad "H1: trust re-checked after the precondition check, before the snapshot" "trust in the mount was lost.*nothing further"
want "H1: ... no probe" "$(nprobes)" 0
# between the stat and the hash of ONE snapshot, and inside chk_file
sn=0; lost_in_snapshot() { sn=$((sn + 1)); if [ "$sn" -ge 4 ]; then SAFE_WHY="descendant mount"; return 1; fi; return 0; }
rm -f "$UNTRUSTED"; world; sn=0; STATE_PATHS="$M/scratch" SAFE=lost_in_snapshot run expect_errno "H1 loss inside the snapshot" pwrite ENOSPC "118:No space left on device" wseq "$M/scratch" wronly 16384 @4096
verdict bad "H1: trust re-checked between the two reads of a snapshot" "trust in the mount was lost"
want "H1: ... no probe" "$(nprobes)" 0
sn=0; lost_in_chk() { sn=$((sn + 1)); if [ "$sn" -ge 2 ]; then SAFE_WHY="identity changed"; return 1; fi; return 0; }
SAFE=lost_in_chk; TRUST_LOST=0; sn=0; chk_file "$M/scratch" 16384 "$REF_SHA"; r=$?
want "H1: chk_file re-checks trust between stat and hash (rc, structural, reason)" "$r/$CTL_STRUCT/${CTL_WHY:0:27}" "1/1/trust in the mount was lost"
SAFE=safe_flag; rm -f "$UNTRUSTED"; chk_file "$M/scratch" 16384 "$REF_SHA" && t_ok || t_bad "H1: chk_file passes while trusted: $CTL_WHY"
wd_prep_led0_trusted() { :; }
SAFE=lost_in_chk; sn=0; TRUST_LOST=0; wd_prep_led0 "$M"; r=$?
want "H1: wd_prep_led0 re-checks trust after the write (rc 1) and the LED was written once" "$r/$(cat "$M/gpio/led")" "1/0"
sn=0; wd_prep_scratch "$M" "$T/ref" 16384 "$REF_SHA"; r=$?
want "H1: wd_prep_scratch re-checks trust between its write and its read" "$r" 1
SAFE=""
# lost after the first case: the NEXT case does nothing
rm -f "$UNTRUSTED"; world
SAFE=safe_flag; RES=""; HOOK_N=0; TRUST_LOST=0; refuse_scratch "H1 case one" 16384 1 >/dev/null; verdict ok "H1: first case runs while trusted" ""
lose
RES=""; refuse_scratch "H1 case two" 16384 1 >/dev/null; verdict bad "H1: the loss is noticed at the next case's start" "trust in the mount was lost"
want "H1: exactly one probe ran" "$(nprobes)" 1
want "H1: the hook fired for the late loss" "$HOOK_N" 1
SAFE=""
# loss during the probe itself (state phase)
rm -f "$UNTRUSTED"; world; export FK_HOOK_AT=1 FK_HOOK='touch "$UNTRUSTED"'
SAFE=safe_flag run refuse_scratch "H1 loss during the probe" 16384 4096
verdict bad "H1: loss after the probe skips the state checks and stops the body" "state=SKIPPED.*no longer ours"
want "H1: hook fired" "$HOOK_N" 1
want "H1: abort reason is given" "${HOOK_MSG:0:12}" "trust in the"
SAFE=""; unset FK_HOOK_AT FK_HOOK; rm -f "$UNTRUSTED"

# ================== H2: evidence
# POST never taken, then a case with a valid POST, then trust lost: nothing is inherited
world
echo AAAA > "$T/f"; P=$FK
set -u
run refuse_led "H2 first, valid" $'2\n'; verdict ok "H2: a valid case" ""
export FK_HOOK_AT=2 FK_HOOK='touch "$UNTRUSTED"'
SAFE=safe_flag run refuse_scratch "H2 second, unsafe" 16384 4096
verdict bad "H2: under set -u an unsafe case does not crash the oracle" "state=SKIPPED"
SAFE=""; unset FK_HOOK_AT FK_HOOK; rm -f "$UNTRUSTED"
REC=$(ls "$DIAG_DIR"/002-*.txt 2>/dev/null | head -n1)
[ -n "$REC" ] && t_ok || { t_bad "H2: the unsafe case was not recorded"; REC=/dev/null; }
grep -q 'state after:  .*<not taken>' "$REC" && t_ok || t_bad "H2: the missing state is shown as '<not taken>'"
grep -q "sha=${REF_SHA:0:8}" <(grep 'state after' "$REC") && t_bad "H2: a missing state shows a hash" || t_ok
# the first case's hash of the LED must not appear as the second case's 'after'
LEDSTATE=$(grep 'state after' "$DIAG_DIR"/001-*.txt | sed 's/.*: //')
grep 'state after' "$REC" | grep -qF "$LEDSTATE" && t_bad "H2: the previous case's state was reused" || t_ok
# one record per case, and the window is complete (no 200-line cut)
world; : > "$FK_CALLS"
{ printf '[1.0] admit  %s\n' "$PEER"; for i in $(seq 1 300); do printf '[1.1]   %s T124 -> R125 (50 bytes) [tag=%s fid=1]\n' "$PEER" "$i"; done; } > "$LOG"
REC_RC=0; REC_OUT=x; REC_DIAG=""; REC_EVID=""; REC_WIRE=""; oracle_record "long window" 1 301 "v" wseq "$M/scratch" wronly 0 @1
want "H2: the whole 300-line window is kept" "$(grep -c 'T124' "$DIAG_DIR"/*long_window.txt)" 300
# sizes in bytes
want "H2: @4072 is recorded as 4072 bytes" "$(redact_args wseq p wronly 0 @4072)" "wseq p wronly 0 <data 4072 bytes>"
want "H2: @4096 is recorded as 4096 bytes" "$(redact_args wseq p wronly 0 @4096)" "wseq p wronly 0 <data 4096 bytes>"
want "H2: @N:C is N bytes" "$(redact_args wseq p wronly 0 @10:Q)" "wseq p wronly 0 <data 10 bytes>"
want "H2: a literal is counted in bytes, not characters" "$(redact_args wseq p wronly 0 'é')" "wseq p wronly 0 <data 2 bytes>"
want "H2: a literal with newline" "$(redact_args wseq p wronly - $'2\n')" "wseq p wronly - <data 2 bytes>"
want "H2: the open operation too" "$(redact_args open p wronly 'é1')" "open p wronly <data 3 bytes>"
# incomplete / inconsistent DIAG records are inconclusive and stop the body
export STUB_LOGADD=""
good_log() { # off count [fid]
  STUB_LOGADD=$(printf '[1.1]   %s T112 -> R113 (24 bytes) [tag=3 fid=100]\n[1.2]   %s T118 -> Rerror "No space left on device" [tag=9 fid=100 off=%s count=%s]\n' "$PEER" "$PEER" "$1" "$2"); export STUB_LOGADD; }
GOOD_DIAG=$'DIAG v1 step=open ret=3 errno=-\nDIAG v1 step=pwrite ret=-1 errno=ENOSPC off=16384 want=4096\nDIAG v1 step=fstat ret=0 errno=-\nDIAG v1 step=close ret=0 errno=-'
GOOD_OUT="RESULT v1 status=err stage=pwrite errno=ENOSPC"
evid_case() { # NAME DIAG OUT RC REGEX
  world; good_log 16384 4072; STUB_DIAG=$2; STUB_OUT=$3; STUB_RC=$4; export STUB_DIAG STUB_OUT STUB_RC
  PROBE=$STUBBIN run refuse_scratch "H2 $1" 16384 4096
  verdict bad "H2 $1" "INCONCLUSIVE.*$5"
  want "H2 $1: flag" "$EVIDENCE_BROKEN" 1
  want "H2 $1: hook" "$HOOK_N" 1
}
world; good_log 16384 4072; STUB_DIAG=$GOOD_DIAG STUB_OUT=$GOOD_OUT STUB_RC=1; export STUB_DIAG STUB_OUT STUB_RC
PROBE=$STUBBIN run refuse_scratch "H2 twin: the stub's complete record passes" 16384 4096
verdict ok "H2: a complete and coherent record is accepted" "evidence=OK"
evid_case "no DIAG at all" "" "$GOOD_OUT" 1 "no DIAG record"
evid_case "missing fstat" $'DIAG v1 step=open ret=3 errno=-\nDIAG v1 step=pwrite ret=-1 errno=ENOSPC off=16384 want=4096\nDIAG v1 step=close ret=0 errno=-' "$GOOD_OUT" 1 "3 lines, 4 expected"
evid_case "missing close" "${GOOD_DIAG%$'\n'*}" "$GOOD_OUT" 1 "3 lines, 4 expected"
evid_case "extra line" "$GOOD_DIAG"$'\nDIAG v1 step=close ret=0 errno=-' "$GOOD_OUT" 1 "5 lines, 4 expected"
evid_case "wrong order" $'DIAG v1 step=open ret=3 errno=-\nDIAG v1 step=fstat ret=0 errno=-\nDIAG v1 step=pwrite ret=-1 errno=ENOSPC off=16384 want=4096\nDIAG v1 step=close ret=0 errno=-' "$GOOD_OUT" 1 "line 2 is fstat, expected pwrite"
evid_case "want is not the bytes asked" "${GOOD_DIAG/want=4096/want=4095}" "$GOOD_OUT" 1 "want=4095"
evid_case "offset differs from the argument" "${GOOD_DIAG/off=16384/off=0}" "$GOOD_OUT" 1 "off=0, the arguments ask for 16384"
evid_case "write step has no want" "${GOOD_DIAG/ want=4096/}" "$GOOD_OUT" 1 "want=<none>"
evid_case "errno shown for a non-negative return" "${GOOD_DIAG/step=fstat ret=0 errno=-/step=fstat ret=0 errno=EIO}" "$GOOD_OUT" 1 "disagrees with errno"
evid_case "errno missing for a negative return" "${GOOD_DIAG/errno=ENOSPC/errno=-}" "$GOOD_OUT" 1 "disagrees with errno"
evid_case "malformed line" "${GOOD_DIAG/step=fstat ret=0/step=fstat ret=zero}" "$GOOD_OUT" 1 "malformed DIAG"
evid_case "RESULT says ok for a failed write" "$GOOD_DIAG" "RESULT v1 status=ok" 0 "does not match the DIAG"
evid_case "RESULT names another errno" "$GOOD_DIAG" "RESULT v1 status=err stage=pwrite errno=EIO" 1 "does not match the DIAG"
evid_case "write returned more than asked" "${GOOD_DIAG/ret=-1 errno=ENOSPC/ret=5000 errno=-}" "RESULT v1 status=ok" 0 "more than the 4096"
evid_case "the probe could not record (exit 4)" "$GOOD_DIAG" "$GOOD_OUT" 4 "(DIAG|diagnostic)"
# a record that is not a leftover: a probe that writes none after one that did
world; good_log 16384 4072; STUB_DIAG=$GOOD_DIAG STUB_OUT=$GOOD_OUT STUB_RC=1; export STUB_DIAG STUB_OUT STUB_RC
PROBE=$STUBBIN run refuse_scratch "H2 first with a record" 16384 4096; verdict ok "H2: first case" ""
good_log 16384 4072; STUB_DIAG=""; export STUB_DIAG
PROBE=$STUBBIN run refuse_scratch "H2 second without a record" 16384 4096
verdict bad "H2: the earlier case's DIAG is not reused" "INCONCLUSIVE.*no DIAG record"
# a record file that cannot be written makes the case inconclusive
world; DIAG_DIR=$T/not-there; export FK_MODE=good
run refuse_scratch "H2 record not writable" 16384 4096
DIAG_DIR=$T/diag
verdict ok "H2: with no usable DIAG_DIR recording is simply off (the script checks the directory itself)" ""
world; chmod 555 "$DIAG_DIR"
if [ "$(id -u)" != 0 ]; then
  run refuse_scratch "H2 record dir read-only" 16384 4096
  verdict bad "H2: a failed record write is inconclusive and stops the body" "INCONCLUSIVE.*record could not be completed"
  want "H2: hook fired for the record failure" "$HOOK_N" 1
fi
chmod 755 "$DIAG_DIR"
# ---- J1: the records are mandatory in phase wdiag
DIAG_REQUIRED=1
world; DIAG_ID=$(stat -c %d:%i "$DIAG_DIR")
run refuse_scratch "J1 baseline" 16384 4096; verdict ok "J1: a record is written when the directory is intact" ""
want "J1: the record is complete (end marker)" "$(tail -n 1 "$DIAG_DIR"/001-*.txt)" "end-of-record"
want "J1: no temporary file is left" "$(find "$DIAG_DIR" -maxdepth 1 -name '.*' ! -name . | wc -l | tr -d ' ')" 0
mv "$DIAG_DIR" "$T/away"
run refuse_scratch "J1 directory gone" 16384 4096
verdict bad "J1: a vanished evidence directory is inconclusive, not 'recording off'" "INCONCLUSIVE.*evidence directory.*gone"
want "J1: the body is stopped" "$HOOK_N/$EVIDENCE_BROKEN" "1/1"
mkdir "$DIAG_DIR"
run refuse_scratch "J1 directory replaced" 16384 4096
verdict bad "J1: a directory with the same name but another identity is inconclusive" "INCONCLUSIVE.*identity changed"
rm -rf "$DIAG_DIR"; mv "$T/away" "$DIAG_DIR"
run refuse_scratch "J1 directory back" 16384 4096; verdict ok "J1: the original directory is accepted again" ""
ln -s "$DIAG_DIR" "$T/linkdir"; SAVE=$DIAG_DIR; DIAG_DIR=$T/linkdir
run refuse_scratch "J1 symlink" 16384 4096; verdict bad "J1: a symlink in place of the directory is refused" "INCONCLUSIVE"
DIAG_DIR=$SAVE
# diag_verify_all
world; DIAG_ID=$(stat -c %d:%i "$DIAG_DIR")
for i in 1 2 3; do run refuse_scratch "J1 rec $i" 16384 4096; done
diag_verify_all 3 && t_ok || t_bad "J1: three complete records verify: $REC_WHY"
diag_verify_all 4 && t_bad "J1: a missing record must not verify" || { [[ $REC_WHY == *"entries, 4 records expected"* ]] && t_ok || t_bad "J1: reason: $REC_WHY"; }
diag_verify_all 2 && t_bad "J1: an extra record must not verify" || t_ok
f2=$(ls "$DIAG_DIR"/002-*.txt); cp "$f2" "$T/f2.bak"
head -n -1 "$T/f2.bak" > "$f2"; diag_verify_all 3 && t_bad "J1: a record without its end marker must not verify" || { [[ $REC_WHY == *"no end marker"* ]] && t_ok || t_bad "J1: reason: $REC_WHY"; }
cp "$T/f2.bak" "$f2"; diag_verify_all 3 && t_ok || t_bad "J1: restored"
sed -i 's/^evidence:   complete and consistent$/evidence:   INCOMPLETE: x/' "$f2"; diag_verify_all 3 && t_bad "J1: a record with incomplete evidence must not verify" || t_ok
cp "$T/f2.bak" "$f2"; rm -f "$f2"; diag_verify_all 3 && t_bad "J1: a vanished record must not verify" || t_ok
cp "$T/f2.bak" "$f2"; : > "$DIAG_DIR/.007.tmp"; diag_verify_all 3 && t_bad "J1: a leftover temporary file must not verify" || t_ok
rm -f "$DIAG_DIR/.007.tmp"; rm -rf "$DIAG_DIR"; mkdir "$DIAG_DIR"; diag_verify_all 3 && t_bad "J1: a replaced directory must not verify" || t_ok
DIAG_REQUIRED=0
# recording that is off by design (no DIAG_DIR) still works for the legacy phases
world; SAVE=$DIAG_DIR; unset DIAG_DIR; run refuse_scratch "J1 recording off" 16384 4096; verdict ok "J1: with no DIAG_DIR the oracle records nothing and is not inconclusive" ""
DIAG_DIR=$SAVE; DIAG_ID=""
# ---- J1: the evidence record itself is validated
world; export STUB_LOGADD=""; good_log 16384 4072
export STUB_DIAG=${GOOD_DIAG/step=fstat ret=0/step=fstat ret=1} STUB_OUT=$GOOD_OUT STUB_RC=1
PROBE=$STUBBIN run refuse_scratch "J1 fstat returning 1" 16384 4096
verdict bad "J1: fstat cannot return 1" "INCONCLUSIVE.*fstat returned 1"
export STUB_DIAG=${GOOD_DIAG/step=close ret=0/step=close ret=2} 
world; good_log 16384 4072; PROBE=$STUBBIN run refuse_scratch "J1 close returning 2" 16384 4096
verdict bad "J1: close cannot return 2" "INCONCLUSIVE.*close returned 2"
export STUB_DIAG=$'DIAG v1 step=open ret=3 errno=-\nDIAG v1 step=pwrite ret=-1 errno=ENOSPC off=16384 want=4096\nDIAG v1 step=fstat ret=0 errno=-\nDIAG v1 step=fsync ret=5 errno=-\nDIAG v1 step=close ret=0 errno=-'
world; good_log 16384 4072; PROBE=$STUBBIN run refuse_scratch "J1 fsync returning 5" 16384 4096 fsync
verdict bad "J1: fsync cannot return 5" "INCONCLUSIVE.*fsync returned 5"
# a DIAG file that already exists (the audit's stale sibling) is never inherited
mktemp() { local d; d=$(command mktemp "$@") || return 1; printf 'DIAG v1 step=open ret=3 errno=-\nSTALE\n' > "$d/diag"; printf '%s\n' "$d"; }
world; PROBE=$REAL run observe_errno "J1 stale DIAG" write - wseq /dev/null wronly - a
RUN_DIAG_SEEN=$(grep -c STALE <<<"$RUN_DIAG")
[[ $MSG == *"evidence=OK"* ]] && [[ $MSG != *"already existed"* ]] && t_ok || t_bad "J1: the case with a stale sibling was judged normally: $MSG"
unset -f mktemp
want "J1: a pre-existing DIAG file was removed before the probe ran (no stale line in the record)" "$RUN_DIAG_SEEN" 0
if [ "$(id -u)" != 0 ]; then
  mktemp() { local d; d=$(command mktemp "$@") || return 1; : > "$d/diag"; chmod 555 "$d"; printf '%s\n' "$d"; echo "$d" > "$T/lockeddir"; }
  RUN_RC=0; run_probe 10 wseq /dev/null wronly - a; unset -f mktemp
  want "J1: a stale DIAG entry that cannot be removed is an error, not an inheritance" "$RUN_RC" "125"
  chmod 755 "$(cat "$T/lockeddir")"; rm -rf "$(cat "$T/lockeddir")"
fi
# the evidence helper alone: a stale-looking line is a malformed or surplus record
evidence_wseq 0 "RESULT v1 status=ok" $'DIAG v1 step=open ret=3 errno=-\nSTALE' wseq /dev/null wronly - a && t_bad "J1: stale text is not evidence" || t_ok
# fills: distinct from the initial content and from each other
printf 'AAAAAAAA' > "$T/small"
f=$(pick_fill "$T/small" 0 1 ""); want "J1: pick_fill skips a letter equal to the reference" "$f" "B"
f=$(pick_fill "$T/small" 0 1 "B"); want "J1: pick_fill honours the exclusion list" "$f" "C"
: > "$T/empty"; pick_fill "$T/empty" 0 1 "" >/dev/null 2>&1 && t_bad "J1: nothing to fill in an empty reference" || t_ok
sh1=$(overlay_sha "$T/ref" 0 4072 B); sh2=$(overlay_sha "$T/ref" 0 4072 C)
[ "$sh1" != "$sh2" ] && [ "$sh1" != "$REF_SHA" ] && t_ok || t_bad "J1: overlay hashes must differ from each other and from the reference"
# the real probe: a DIAG file that cannot be appended
: > "$T/tgt"
E9P_PROBE_DIAG=$T/nodir/x "$REAL" wseq "$T/tgt" wronly 0 @5 >/dev/null 2>&1; want "H2: unusable DIAG path: usage-class exit, before any write" "$?/$(wc -c < "$T/tgt" | tr -d ' ')" "2/0"
E9P_PROBE_DIAG=/dev/full "$REAL" wseq "$T/tgt" wronly 0 @5 >/dev/null 2>&1; want "H2: a DIAG line that fails to be written: exit 4" "$?" 4
# a DIAG file that already has content is never extended (audit M002-J): nothing attempted
: > "$T/tgt"; printf 'DIAG v1 step=open ret=3 errno=-\n' > "$T/dg0"
E9P_PROBE_DIAG=$T/dg0 "$REAL" wseq "$T/tgt" wronly 0 @5 >/dev/null 2>&1; want "J1: pre-existing DIAG content: usage-class exit, target untouched, record untouched" "$?/$(wc -c < "$T/tgt" | tr -d ' ')/$(wc -l < "$T/dg0" | tr -d ' ')" "2/0/1"
: > "$T/dg0"; E9P_PROBE_DIAG=$T/dg0 "$REAL" wseq "$T/tgt" wronly 0 @5 >/dev/null 2>&1; want "J1: an EMPTY existing DIAG file is fine" "$?" 0
# the DIAG lines and the file are what really happened
: > "$T/tgt"; : > "$T/dg"; E9P_PROBE_DIAG=$T/dg "$REAL" wseq "$T/tgt" wronly 100 @10:Z > "$T/o"
want "H2: real probe, @10:Z at 100" "$(wc -c < "$T/tgt" | tr -d ' ')/$(sed -n 's/.*step=pwrite.*\(off=[0-9]* want=[0-9]*\)/\1/p' "$T/dg")" "110/off=100 want=10"
want "H2: fill character" "$(tail -c 10 "$T/tgt")" "ZZZZZZZZZZ"

# ================== L1: composition of a record (audit M002-L)
# the auditor's injection: a filter that consumed its input and failed
failing_indent() { sed() { if [[ $# == 1 && $1 == 's/^/  /' ]]; then cat >/dev/null; return 1; fi; command sed "$@"; }; }
world; failing_indent; run refuse_scratch "L1 indent filter fails after consuming" 16384 4096; unset -f sed
verdict bad "L1: a failed indentation filter is inconclusive and ends the body" "INCONCLUSIVE.*(filter that indents|could not be completed)"
want "L1: the hook fired once" "$HOOK_N/$EVIDENCE_BROKEN" "1/1"
want "L1: no record file, no temporary" "$(ls -A "$DIAG_DIR" | wc -l | tr -d ' ')" 0
# a filter that succeeds but drops the lines
dropping_indent() { sed() { if [[ $# == 1 && $1 == 's/^/  /' ]]; then cat >/dev/null; echo "  only one"; return 0; fi; command sed "$@"; }; }
world; dropping_indent; run refuse_scratch "L1 indent filter drops lines" 16384 4096; unset -f sed
verdict bad "L1: lines that did not reach the record intact (filter status 0)" "INCONCLUSIVE.*did not reach the record intact"
want "L1: nothing written" "$(ls -A "$DIAG_DIR" | wc -l | tr -d ' ')" 0
# the same two failures, but ONLY for one section at a time (so that neither check can hide behind the other)
sel_indent() { # MARK MODE(fail|drop)
  eval "sed() { if [[ \$# == 1 && \$1 == 's/^/  /' ]]; then local in; in=\$(cat); if [[ \$in == *'$1'* ]]; then $( [ "$2" = fail ] && echo 'return 1' || echo 'echo "  only one"; return 0' ); fi; printf '%s\\n' \"\$in\" | command sed 's/^/  /'; return \${PIPESTATUS[1]}; fi; command sed \"\$@\"; }"
}
for mark in 'DIAG v1' 'T118'; do for mode in fail drop; do
  world; sel_indent "$mark" "$mode"; run refuse_scratch "L1 only '$mark' section ($mode)" 16384 4096; unset -f sed
  verdict bad "L1: a $mode of the '$mark' section alone is inconclusive" "INCONCLUSIVE.*(filter that indents|did not reach the record intact)"
  want "L1 ($mark/$mode): nothing written" "$(ls -A "$DIAG_DIR" | wc -l | tr -d ' ')" 0
done; done
# corruption of the COMPLETED file between the rename and the last hash
world; sha256sum() { if [ "${1:-}" = -- ] && [[ ${2:-} == */[0-9][0-9][0-9]-*.txt ]]; then echo X >> "$2"; fi; command sha256sum "$@"; }
run refuse_scratch "L1 corrupt after the rename" 16384 4096; unset -f sha256sum
verdict bad "L1: the completed file is hashed against the composed record" "INCONCLUSIVE.*not the composed one"
# the window reader fails (either side of the pipeline that used to be there)
world; sed() { if [[ $1 == -n ]]; then cat >/dev/null; return 1; fi; command sed "$@"; }
run ctl_scratch "L1 window read fails" 0 1 "$(pick_fill "$T/ref" 0 1 "")"; unset -f sed
verdict bad "L1: a failed window read is inconclusive" "INCONCLUSIVE"
world; awk() { return 1; }
run refuse_scratch "L1 second window reader fails" 16384 4096; unset -f awk
verdict bad "L1: the independent re-read of the window must succeed" "INCONCLUSIVE.*re-reading the log window failed"
# a log that disappears before the record is composed
world; REC_RC=0; REC_OUT=x; REC_DIAG=""; REC_EVID=""; REC_WIRE=""
SAVELOG=$LOG; LOG=$T/no-such-log; oracle_record "L1 log gone" 1 3 "v" wseq "$M/scratch" wronly 0 @1; rc=$?; LOG=$SAVELOG
want "L1: an unreadable log for a non-empty window fails the record" "$rc/$(ls -A "$DIAG_DIR" | wc -l | tr -d ' ')" "1/0"
# the marker comes last and only after a good composition: every completed record ends with it, exactly once
world; run refuse_scratch "L1 marker" 16384 4096
want "L1: exactly one end marker, last" "$(grep -c '^end-of-record$' "$DIAG_DIR"/001-*.txt)/$(tail -n 1 "$DIAG_DIR"/001-*.txt)" "1/end-of-record"
# DIAG lines and raw exchanges are in the record, intact
grep -qF '  DIAG v1 step=pwrite ret=-1 errno=ENOSPC off=16384 want=4096' "$DIAG_DIR"/001-*.txt && t_ok || t_bad "L1: the DIAG lines are not in the record"
grep -qE '^  \[[0-9.]+\]   127.0.0.1:40000 T118 -> Rerror "No space left on device" \[tag=[0-9]+ fid=[0-9]+ off=16384 count=4072\]$' "$DIAG_DIR"/001-*.txt && t_ok || t_bad "L1: the raw exchange is not in the record"
# readback by hash: corrupt the temporary file at the moment of the first hash (stdin) ...
world; sha256sum() { if [ $# -eq 0 ]; then local t; for t in "$DIAG_DIR"/.*.tmp; do [ -f "$t" ] && echo X >> "$t"; done; fi; command sha256sum "$@"; }
run refuse_scratch "L1 corrupt at first hash" 16384 4096; unset -f sha256sum
verdict bad "L1: corruption of the temporary file is caught by the read-back" "INCONCLUSIVE.*does not read back intact"
want "L1: the corrupt temporary is removed" "$(ls -A "$DIAG_DIR" | wc -l | tr -d ' ')" 0
# ... and at the second hash (the file's own)
world; sha256sum() { if [ "${1:-}" = -- ] && [[ ${2:-} == *.tmp ]]; then echo X >> "$2"; fi; command sha256sum "$@"; }
run refuse_scratch "L1 corrupt at second hash" 16384 4096; unset -f sha256sum
verdict bad "L1: corruption before the file's own hash is caught too" "INCONCLUSIVE.*does not read back intact"

# ================== L2: the final check against what was written
three() { world; DIAG_ID=$(stat -c %d:%i "$DIAG_DIR"); DIAG_REQUIRED=1; for i in 1 2 3; do run refuse_scratch "L2 rec $i" 16384 4096; done; }
three; diag_verify_all 3 && t_ok || t_bad "L2: three untouched records verify: $REC_WHY"
want "L2: names, hashes and cases are remembered per sequence" "${#REC_NAME[@]}/${#REC_HASH[@]}/${REC_CASE[2]}" "3/3/L2 rec 2"
for how in copy-over strip-diag truncate corrupt remove swap-names; do
  three
  f1=$(ls "$DIAG_DIR"/001-*.txt); f2=$(ls "$DIAG_DIR"/002-*.txt)
  case $how in
    copy-over)  cp "$f2" "$f1";;
    strip-diag) sed -i '/DIAG v1 step=/d' "$f1";;
    truncate)   head -c 80 "$f1" > "$T/trunc" && cp "$T/trunc" "$f1";;
    corrupt)    sed -i 's/^probe rc:   1/probe rc:   0/' "$f1";;
    remove)     rm -f "$f1";;
    swap-names) mv "$f1" "$T/x1"; mv "$f2" "$f1"; mv "$T/x1" "$f2";;
  esac
  if diag_verify_all 3; then t_bad "L2 $how: the final check certified a changed record"; else t_ok; fi
done
# the reasons are specific
three; f1=$(ls "$DIAG_DIR"/001-*.txt); cp "$(ls "$DIAG_DIR"/002-*.txt)" "$f1"; diag_verify_all 3
[[ $REC_WHY == *"sha256 differs"* ]] && t_ok || t_bad "L2: copy-over reason: $REC_WHY"
# the file that still has all its lines but another content (no marker or header is missing)
three; f1=$(ls "$DIAG_DIR"/001-*.txt); sed -i 's/ENOSPC/EIO   /' "$f1"; diag_verify_all 3 && t_bad "L2: an edited errno must not verify" || t_ok
# a record replaced by a hard link / symlink to another
three; f1=$(ls "$DIAG_DIR"/001-*.txt); cp "$f1" "$T/keep1"; rm -f "$f1"; ln -s "$(ls "$DIAG_DIR"/002-*.txt)" "$f1"; diag_verify_all 3 && t_bad "L2: a symlink in place of a record must not verify" || t_ok
# two records for the same case are not ten distinct cases
world; DIAG_ID=$(stat -c %d:%i "$DIAG_DIR"); run refuse_scratch "L2 same case" 16384 4096; run refuse_scratch "L2 same case" 16384 4096
diag_verify_all 2 && t_bad "L2: two records of one case must not verify as two cases" || { [[ $REC_WHY == *"same case"* ]] && t_ok || t_bad "L2: same-case reason: $REC_WHY"; }
# nothing was remembered: a directory full of plausible files is not evidence
three; oracle_records_reset; diag_verify_all 3 && t_bad "L2: files without remembered hashes must not verify" || t_ok
DIAG_REQUIRED=0; DIAG_ID=""

# ================== state change stops the body (audit M002-L); client divergence does not
world; export FK_HOOK_AT=1 FK_HOOK="echo 1 > '$M/gpio/led'"
ORACLE_STRICT=1 run refuse_led "L3 state changed by the refused write" $'2\n'
verdict bad "L3: a changed state is reported" "state=FAIL.*changed"
want "L3: strict mode stops the body before the next preparation" "$HOOK_N" 1
want "L3: the evidence of the change is kept (record written)" "$(ls "$DIAG_DIR"/*.txt | wc -l | tr -d ' ')" 1
grep -q 'state after:  .*size=' "$DIAG_DIR"/001-*.txt && t_ok || t_bad "L3: the record lacks the state after"
# the same, detected only by the before/after sample (no CTL_POST command)
world; export FK_HOOK_AT=1 FK_HOOK="echo 1 > '$M/gpio/led'"
ORACLE_STRICT=1 STATE_PATHS="$M/gpio/led" run expect_errno "L3 sampled change" write EIO "118:Invalid argument" wseq "$M/gpio/led" wronly,trunc - $'2\n'
verdict bad "L3: the sampled before/after difference is reported" "state=FAIL.*changed"
want "L3: ... and stops the body in strict mode" "$HOOK_N" 1
world; export FK_HOOK_AT=1 FK_HOOK="echo 1 > '$M/gpio/led'"; ORACLE_STRICT=0 run refuse_led "L3 lenient" $'2\n'
want "L3: outside the strict phase nothing stops" "$HOOK_N" 0
unset FK_HOOK_AT FK_HOOK
world; export FK_MODE=zero; ORACLE_STRICT=1 run refuse_scratch "L3 isolated client divergence" 16384 4096
verdict bad "L3: zero bytes with sound state and protocol is a diagnostic result" "client=FAIL protocol=PASS state=PASS"
want "L3: ... and does NOT stop the body" "$HOOK_N" 0
unset FK_MODE

# ================== H4: configuration of M002-F A
sc() { wdiag_static_check "$@" && echo yes || echo "no: $WD_WHY"; }
want "H4: the historical setup" "$(sc 8192 4096 '' '--msize 4096 --conns 1 --waiting 1')" yes
want "H4: order is irrelevant" "$(sc 8192 4096 '' '--waiting 1 --msize 4096 --conns 1')" yes
want "H4: the old defaults (8192, four connections) are refused" "$(sc 8192 4096 '' '--conns 4 --waiting 1 --grace-ms 3000' | cut -c1-3)" "no:"
want "H4: --msize 8192" "$(sc 8192 4096 '' '--msize 8192 --conns 1 --waiting 1' | cut -c1-3)" "no:"
want "H4: two connections" "$(sc 8192 4096 '' '--msize 4096 --conns 2 --waiting 1' | cut -c1-3)" "no:"
want "H4: no waiting slot" "$(sc 8192 4096 '' '--msize 4096 --conns 1 --waiting 0' | cut -c1-3)" "no:"
want "H4: an extra option" "$(sc 8192 4096 '' '--msize 4096 --conns 1 --waiting 1 --grace-ms 10' | cut -c1-3)" "no:"
want "H4: a duplicate option cannot hide a second value" "$(sc 8192 4096 '' '--msize 4096 --conns 1 --waiting 1 --conns 4' | cut -c1-3)" "no:"
want "H4: a missing option" "$(sc 8192 4096 '' '--msize 4096 --conns 1' | cut -c1-3)" "no:"
want "H4: MSIZE other than 8192" "$(sc 4096 4096 '' '--msize 4096 --conns 1 --waiting 1' | cut -c1-3)" "no:"
want "H4: EXPECT_NEGOTIATED other than 4096" "$(sc 8192 8192 '' '--msize 4096 --conns 1 --waiting 1' | cut -c1-3)" "no:"
want "H4: EXPECT_NEGOTIATED empty" "$(sc 8192 '' '' '--msize 4096 --conns 1 --waiting 1' | cut -c1-3)" "no:"
want "H4: extra mount options" "$(sc 8192 4096 ',cache=loose' '--msize 4096 --conns 1 --waiting 1' | cut -c1-3)" "no:"
want "H4: the iounit is 4072 and 4072 + 24 = 4096" "$WD_IOUNIT/$((WD_IOUNIT + 24))" "4072/4096"
# wire gate on synthetic server logs
gate_log() { # REQ ACC SRV CONNS WAITING [PEER]
  printf 'listening on 127.0.0.1:5640 server_max_msize=%s fids=64 conns=%s waiting=%s grace=3000ms setup=0ms frame_timeout=0ms\n' "$3" "$4" "$5" > "$T/g.log"
  [ -n "${6-x}" ] && printf '[1.0]   %s Tversion msize=%s -> Rversion msize=%s\n' "${6-$PEER}" "$1" "$2" >> "$T/g.log"; }
gate() { # REQ ACC SRV NEG CONNS WAITING [PEER]
  gate_log "$1" "$2" "$3" "$5" "$6" "${7-$PEER}"
  msize_collect "$T/g.log" "x x 9p trans=tcp,msize=$4" 8192; EXPECT_NEGOTIATED=4096
  unset SESSION_PEER WIRE_IOUNIT
  if wdiag_wire_gate "$T/g.log"; then echo "yes $SESSION_PEER $WIRE_IOUNIT"; else echo "no: $WD_WHY"; fi; SESSION_PEER=$PEER; WIRE_IOUNIT=4072; }
want "H4: gate passes on 8192 -> 4096, one connection" "$(gate 8192 4096 4096 4096 1 1)" "yes $PEER 4072"
want "H4: kernel reports 8192 (server limit not applied)" "$(gate 8192 8192 8192 8192 1 1 | cut -c1-3)" "no:"
want "H4: the case of audit M002-H (8192/8192 and four connections) stops before writing" "$(gate 8192 8192 8192 8192 4 1 | cut -c1-3)" "no:"
want "H4: negotiated differs from the wire" "$(gate 8192 4096 4096 8192 1 1 | cut -c1-3)" "no:"
want "H4: the client asked for something else" "$(gate 4096 4096 4096 4096 1 1 | cut -c1-3)" "no:"
want "H4: four connections" "$(gate 8192 4096 4096 4096 4 1 | cut -c1-3)" "no:"
want "H4: two waiting" "$(gate 8192 4096 4096 4096 1 2 | cut -c1-3)" "no:"
want "H4: no Tversion in the log" "$(gate 8192 4096 4096 4096 1 1 '' | cut -c1-3)" "no:"
want "H4: an unreadable log" "$(unset SESSION_PEER; msize_collect "$T/none" "x x 9p msize=4096" 8192; wdiag_wire_gate "$T/none" && echo yes || echo no)" no

# ================== H5: offsets and close
OFFBIG=4294967296
: > "$T/o64"; E9P_PROBE_DIAG=$T/d64 "$REAL" wseq "$T/o64" wronly "$OFFBIG" @1 > "$T/out64"; rc=$?
if [ "$rc" = 0 ]; then   # this probe has a 64-bit off_t (the 32-bit CI job builds a 32-bit probe)
  want "H5 64-bit off_t: 2^32 is representable and recorded as used" "$(sed -n 's/.*step=pwrite.* off=\([0-9]*\) want.*/\1/p' "$T/d64")" "$OFFBIG"
  want "H5 64-bit off_t: the byte lands at 2^32" "$(stat -c %s "$T/o64")" "$((OFFBIG + 1))"
else
  want "H5 32-bit off_t probe: 2^32 is refused (usage error), nothing opened or recorded" "$rc/$(test -e "$T/d64" && wc -c < "$T/d64" | tr -d ' ' || echo 0)/$(wc -c < "$T/o64" | tr -d ' ')" "2/0/0"
fi
rm -f "$T/o64"
for badoff in 99999999999999999999 9223372036854775808 -1 1x ''; do
  : > "$T/o"; "$REAL" wseq "$T/o" wronly "$badoff" @1 >/dev/null 2>&1; r=$?
  want "H5: offset '$badoff' is a usage error (no open, no write)" "$r/$(wc -c < "$T/o" | tr -d ' ')" "2/0"
done
: > "$T/o"; "$REAL" wseq "$T/o" wronly 9223372036854775807 @1 >/dev/null 2>&1; want "H5: offset + length overflowing off_t is refused" "$?/$(wc -c < "$T/o" | tr -d ' ')" "2/0"
"$REAL" pwrite "$T/o" 99999999999999999999 1 >/dev/null 2>&1; want "H5: pwrite ERANGE offset" "$?" 2
"$REAL" pwrite "$T/o" 0 1x >/dev/null 2>&1; want "H5: pwrite length with trailing junk" "$?" 2
"$REAL" pwrite "$T/o" 0 -1 >/dev/null 2>&1; want "H5: pwrite negative length" "$?" 2
"$REAL" truncate "$T/o" 99999999999999999999 >/dev/null 2>&1; want "H5: truncate ERANGE length" "$?" 2
# 32-bit: the audit's counterexample (4294967296 became 0 and wrote at offset 0)
if cc -m32 -std=c99 -Wall -Wextra -Werror "$ROOT/tests/errno_probe.c" -o "$T/ep32" 2>/dev/null && "$T/ep32" stat "$T" >/dev/null 2>&1; then
  : > "$T/o32"; E9P_PROBE_DIAG=$T/d32 "$T/ep32" wseq "$T/o32" wronly "$OFFBIG" @1 >/dev/null 2>&1; r=$?
  want "H5 32-bit: 4294967296 is refused before the file is opened" "$r/$(wc -c < "$T/o32" | tr -d ' ')/$(test -e "$T/d32" && wc -c < "$T/d32" | tr -d ' ' || echo 0)" "2/0/0"
  : > "$T/o32"; "$T/ep32" wseq "$T/o32" wronly 4294967295 @1 >/dev/null 2>&1; want "H5 32-bit: 4294967295 does not fit with one more byte" "$?" 2
  : > "$T/o32"; E9P_PROBE_DIAG=$T/d32b "$T/ep32" wseq "$T/o32" wronly 100 @1 > /dev/null 2>&1
  want "H5 32-bit: a representable offset is recorded as used" "$(grep -c 'off=100 want=1' "$T/d32b")/$(wc -c < "$T/o32" | tr -d ' ')" "1/101"
  : > "$T/o32"; "$T/ep32" pwrite "$T/o32" "$OFFBIG" 1 >/dev/null 2>&1; want "H5 32-bit: pwrite refuses it too" "$?" 2
  "$T/ep32" truncate "$T/o32" "$OFFBIG" >/dev/null 2>&1; want "H5 32-bit: truncate refuses it too" "$?" 2
  echo "INFO  32-bit probe tests ran (cc -m32)"
else
  echo "INFO  32-bit probe tests SKIPPED: this host cannot build and run -m32 binaries"
fi
# the isolated close error (a probe whose close(2) fails after the data went out)
: > "$T/c"; "$CF" pwrite "$T/c" 0 3 > "$T/o"; rc=$?
want "H5: legacy pwrite reports an isolated close error" "$rc/$(cat "$T/o")" "1/RESULT v1 status=err stage=close errno=EPIPE"
: > "$T/c"; "$CF" open "$T/c" wronly hi > "$T/o"; rc=$?
want "H5: open+write reports an isolated close error" "$rc/$(cat "$T/o")" "1/RESULT v1 status=err stage=close errno=EPIPE"
: > "$T/c"; "$CF" open "$T/c" wronly > "$T/o"; rc=$?
want "H5: open alone too" "$rc/$(cat "$T/o")" "1/RESULT v1 status=err stage=close errno=EPIPE"
: > "$T/c"; : > "$T/dg"; E9P_PROBE_DIAG=$T/dg "$CF" wseq "$T/c" wronly 0 hello > "$T/o"; rc=$?
want "H5: wseq reports it and records it" "$rc/$(cat "$T/o")/$(grep -c 'step=close ret=-1 errno=EPIPE' "$T/dg")" "1/RESULT v1 status=err stage=close errno=EPIPE/1"
: > "$T/dg"; E9P_PROBE_DIAG=$T/dg "$REAL" pwrite "$T/c" 0 3 > "$T/o"; want "H5: without the fault the same call is ok" "$(cat "$T/o")" "RESULT v1 status=ok"
# a failed write still wins over a close error (call order)
"$CF" pwrite /dev/full 0 3 > "$T/o"; want "H5: the first failure in call order is reported" "$(cat "$T/o")" "RESULT v1 status=err stage=pwrite errno=ENOSPC"

echo "test_wdiag: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
