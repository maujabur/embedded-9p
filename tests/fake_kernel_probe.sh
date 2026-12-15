#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# TEST DOUBLE ONLY. Stands in for "errno_probe running on a kernel 9p mount" in
# the unprivileged simulation (tests/test_script_e2e.sh, tests/test_wdiag.sh).
# It is installed as the run's errno_probe and emulates, for "wseq", what the
# real kernel + server exchange would look like: it appends the server log lines
# (open, Twrite segments, clunk) to FK_LOG and produces the DIAG record and the
# RESULT line. Accepted writes are really performed, by the real probe
# (FK_REAL), on the plain directory that plays the mount. Everything else is
# delegated unchanged. It proves nothing about the kernel.
#
# Switches (environment):
#   FK_REAL, FK_LOG, FK_CALLS   real probe, server log file, file of one line per call
#   FK_PEER                     connection shown in the log (default 127.0.0.1:40000)
#   FK_MODE                     good (default) | noop | zero | forged | nodiag | contradict | rread
#       noop    a "successful" probe that prints RESULT ok and does NOTHING
#               (the second counterexample of audit M002-H)
#       zero    refusals return 0 bytes (the phenomenon of M002-F A) with the
#               server's Rerror in the log
#       forged  prints a refusal and appends ONE unrelated T118 Rerror line
#               (the third counterexample)
#       nodiag  writes normally but produces no DIAG record
#       contradict  a refused 4096-byte write is followed, on the same fid, by
#               an Rwrite for the remaining 24 bytes (audit M002-J, J2)
#       rread   accepted writes are answered with an Rread (R117) carrying the
#               right count (audit M002-J, J3)
#   FK_HOOK_AT=N FK_HOOK=CMD    run CMD (eval) at the start of the N-th wseq call
#   FK_SEG                      iounit used to split (default 4072)
set -u
: "${FK_REAL:?}" "${FK_LOG:?}" "${FK_CALLS:?}"
echo "$*" >> "$FK_CALLS"
[ "${1:-}" = wseq ] || exec "$FK_REAL" "$@"

path=$2 offarg=$4 data=$5 sync=${6:-}
n=$(grep -c '^wseq' "$FK_CALLS")
if [ -n "${FK_HOOK_AT:-}" ] && [ "$n" = "$FK_HOOK_AT" ]; then eval "${FK_HOOK:?}"; fi
mode=${FK_MODE:-good}
peer=${FK_PEER:-127.0.0.1:40000}
seg=${FK_SEG:-4072}
state=${FK_CALLS}.ids
[ -f "$state" ] || echo "10 100" > "$state"
read -r tag fid < "$state"

if [[ $data =~ ^@([0-9]+)(:[A-Za-z0-9])?$ ]]; then len=${BASH_REMATCH[1]}; else len=$(printf '%s' "$data" | wc -c | tr -d ' '); fi
off=0; [ "$offarg" != "-" ] && off=$offarg
wstep=pwrite; if [ "$offarg" = "-" ]; then wstep="write"; fi
stamp() { echo "$(date +%s).000"; }
logl() { printf '[%s]   %s T%s -> %s\n' "$(stamp)" "$peer" "$1" "$2" >> "$FK_LOG"; }
nexttag() { tag=$((tag + 1)); echo "$tag"; }
diag() { [ -n "${E9P_PROBE_DIAG:-}" ] && [ "$mode" != nodiag ] && echo "$1" >> "$E9P_PROBE_DIAG"; return 0; }
doff=""; [ "$wstep" = pwrite ] && doff=" off=$off"

# does the emulated server refuse? (the LED takes only "0\n"/"1\n"; scratch has a 16384-byte capacity)
refuse=""; en=""
case $path in
  */gpio/led) case $data in $'0\n'|$'1\n') ;; *) refuse="Invalid argument"; en=EIO;; esac;;
  */scratch)  [ "$off" -ge 16384 ] && { refuse="No space left on device"; en=ENOSPC; };;
esac

open_log() { fid=$((fid + 1)); logl 110 "R111 (13 bytes) [tag=$(nexttag) fid=1]"
             logl 112 "R113 (24 bytes) [tag=$(nexttag) fid=$fid]"; }
close_log() { logl 120 "R121 (7 bytes) [tag=$(nexttag) fid=$fid]"; echo "$tag $fid" > "$state"; }

case $mode in
  noop) echo "RESULT v1 status=ok"; exit 0;;
  forged)
    echo "[1.000]   $peer T118 -> Rerror \"No space left on device\" [tag=7 fid=9 off=0 count=99]" >> "$FK_LOG"
    echo "RESULT v1 status=err stage=pwrite errno=ENOSPC"; exit 1;;
esac

if [ -z "$refuse" ]; then
  open_log
  o=$off; left=$len
  while [ "$left" -gt 0 ]; do
    c=$left; [ "$c" -gt "$seg" ] && c=$seg
    rty=119; [ "$mode" = rread ] && rty=117
    logl 118 "R$rty (11 bytes) [tag=$(nexttag) fid=$fid off=$o count=$c rcount=$c]"
    o=$((o + c)); left=$((left - c))
  done
  close_log
  [ "$mode" = nodiag ] && unset E9P_PROBE_DIAG
  exec "$FK_REAL" "$@"
fi

# refusal
open_log
c=$len; [ "$c" -gt "$seg" ] && c=$seg
logl 118 "Rerror \"$refuse\" [tag=$(nexttag) fid=$fid off=$off count=$c]"
if [ "$mode" = contradict ] && [ "$len" -gt "$seg" ]; then
  logl 118 "R119 (11 bytes) [tag=$(nexttag) fid=$fid off=$((off + c)) count=$((len - c)) rcount=$((len - c))]"
fi
close_log
diag "DIAG v1 step=open ret=3 errno=-"
if [ "$mode" = zero ]; then
  diag "DIAG v1 step=$wstep ret=0 errno=-$doff want=$len"
else
  diag "DIAG v1 step=$wstep ret=-1 errno=$en$doff want=$len"
fi
diag "DIAG v1 step=fstat ret=0 errno=-"
[ "$sync" = fsync ] && diag "DIAG v1 step=fsync ret=0 errno=-"
diag "DIAG v1 step=close ret=0 errno=-"
if [ "$mode" = zero ]; then echo "RESULT v1 status=short stage=$wstep wrote=0 want=$len"; exit 3; fi
echo "RESULT v1 status=err stage=$wstep errno=$en"; exit 1
