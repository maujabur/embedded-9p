# SPDX-License-Identifier: MIT
# shellcheck shell=bash
# shellcheck disable=SC2034,SC2178,SC2128  # globals read by callers; per-line arrays
#
# Oracle for negative tests (audit C10, M002-R finding R2). Source it; the
# caller defines say(), ok() and bad() and sets:
#   PROBE          path to the errno_probe binary (required)
#   PROBE_PREFIX   e.g. "sudo" to run the probe as root
#   PROBE_TIMEOUT  seconds for the probe (default 30); BOUND for each read (15)
#   LOG            server -v log; REQUIRED whenever a Rerror is demanded
#   ALIVE          name of a function returning 0 while the session works
#   STATE_PATHS    files whose size+sha256 must be READABLE before and after
#                  and equal (space separated; no spaces inside names)
#   ABSENT_PATHS   paths that must not exist afterwards (failed create/mkdir)
#
# expect_errno  DESC STAGE ERRNO RERROR PROBE_ARG...
# observe_errno DESC STAGE RERROR PROBE_ARG...
#   STAGE is the syscall that must fail, ALWAYS exact (even when the errno is
#   left open): a failure at another stage, or a local/resource failure such as
#   EMFILE or ENOMEM, measures nothing about the server and fails.
#   RERROR is "<type>:<text>" (for example "118:Invalid argument"; "*:text" for any
#   request type), or "-"
#   to say that the kernel may legitimately refuse before asking the server.
#   Anything else needs LOG: a missing or unreadable log is a FAILURE, never a
#   skipped check.
#
# expect_errno passes only if ALL hold:
#   1. before: ALIVE passes and every STATE_PATH can be snapshotted;
#   2. the probe ended by itself: no timeout (it is killed with -k), no
#      abnormal status (rc >= 128, e.g. a crash), and printed exactly ONE
#      line, a well-formed "RESULT v1 ..." whose status, exit code, stage and
#      errno agree with each other and with what the test asked for. Success,
#      a short write, a disconnect-class errno (unless asked for), a usage
#      error or a different stage are failures;
#   3. RERROR (when not "-"): the server logged Rerror "<text>" for a T<type>
#      request INSIDE the probe's own window: lines written after the probe
#      started and before it returned (not by the surrounding reads);
#   4. after: every snapshot succeeds and equals the "before" one (size and
#      digest, both read successfully), ABSENT_PATHS are absent, ALIVE passes;
#   5. the server logged no admit/close from before the probe until after the
#      last check above: same connection throughout.
# observe_errno is the same except that the errno is free (any errno that is not
# disconnect-class and not a local/resource failure): used where the kernel's
# mapping is not known in advance and must be recorded, not presumed.
#
# Three verdicts (M002-G). The criteria above are unchanged; they are now
# reported separately and ALL must pass:
#   client    what the client process saw: the probe's own result (status, exit
#             code, stage, errno). A short write, a zero-byte return for a
#             positive request, a success, a local or transport failure, a
#             different stage or errno all FAIL here, never as a refusal.
#   protocol  what the server answered: the expected Rerror inside the probe's
#             own log window (n/a when RERROR is "-").
#   state     integrity: session alive before and after, STATE_PATHS identical,
#             ABSENT_PATHS absent, same connection throughout.
# A functional failure of one verdict no longer hides the others: once the probe
# has run, the protocol and state checks are still made and reported, provided
# it is SAFE. SAFE (optional) names a function that returns 0 while it is safe
# to touch the mount again; when it fails the state checks are SKIPPED (reported
# as such, the case fails) instead of operating on a mount that is in doubt.
# DIAG_DIR (optional) names an existing directory: one text file per case keeps
# the probe's raw output and exit status, its DIAG lines (one per system call:
# return value, errno only if negative, separate close result), the log window
# n0..n1 with the server's own lines (tag, fid, offset, count; never payload),
# the state before and after, and the three verdicts. The data a probe writes is
# not recorded, only its length.
#
# M002-I (audit M002-H findings H1-H3):
#  * Trust gate (H1). SAFE is consulted BEFORE the precondition checks, again
#    immediately before the probe, and after it. When it fails before the probe
#    nothing at all is done to the mount (no ALIVE, no snapshot, no probe). Any
#    loss of trust sets TRUST_LOST=1 and calls the function named by
#    ORACLE_ABORT_HOOK (if any) with the reason: the script ends the body there
#    and only the protected cleanup runs.
#  * Evidence integrity (H2). Every per-case field is initialised; a field that
#    was not taken is shown as "<not taken>", never as an earlier case's value.
#    For "wseq" the probe's DIAG record must be complete and consistent with its
#    RESULT line and with the arguments (sequence, byte counts, offset), else the
#    case is INCONCLUSIVE and EVIDENCE_BROKEN=1 (also calls ORACLE_ABORT_HOOK).
#  * Correlation (H3). For "wseq" the protocol verdict is not "a line with the
#    right text exists": it needs, inside the probe's own window and on ONE
#    connection (SESSION_PEER if set), an open of a fid by this probe, followed
#    by the Twrite segment(s) on that fid with contiguous offsets from the
#    requested one, counts within WIRE_IOUNIT, and the first segment answered as
#    expected (Rerror text, or Rwrite with rcount == count). It is a record of
#    what the server BUILT as a reply; it does not prove that the process
#    received it (that is the client verdict).
#  * expect_write_ok: a write that must succeed (a control) is checked with the
#    same rigour: DIAG, wire and the content/size/hash before and after
#    (CTL_PRE / CTL_POST: a command and arguments in an array, cleared by the
#    case that consumed them).
#
# Privileged probes: when PROBE_PREFIX is set (root), PROBE_GUARD must name a
# function that approves the exact probe binary and arguments immediately
# before EVERY invocation; without a guard the call is refused.

log_count()  { if [ -n "${LOG:-}" ] && [ -r "$LOG" ]; then wc -l < "$LOG"; else echo 0; fi; }
log_events() { if [ -n "${LOG:-}" ] && [ -r "$LOG" ]; then
                 grep -cE '^\[[0-9.]+\] (admit|close) ' "$LOG"; else echo 0; fi; }

# Every read is time-bounded and killed if it ignores TERM.
bounded() { timeout -k 2 "${BOUND:-15}" "$@"; }

# "size=N sha=H" for one path; non-zero if ANY step failed.
snapshot() {
  local sz sum
  sz=$(bounded stat -c 'size=%s mode=%a' -- "$1" 2>/dev/null) || return 1
  sum=$(bounded sha256sum -- "$1" 2>/dev/null) || return 1
  printf '%s sha=%s' "$sz" "${sum%% *}"
}

# run_probe SECONDS ARGS... : sets RUN_OUT and RUN_RC (no subshell). The output
# goes to a FILE, not a pipe: a grandchild that outlives the probe (and ignores
# TERM/KILL of its group) would keep a pipe open and make the caller wait for
# it; with a file the wait ends when the probe itself is gone. (Found on CI.)
run_probe() {
  local secs=$1 f
  shift
  RUN_OUT=""; RUN_DIAG=""
  if [ -n "${PROBE_PREFIX:-}" ]; then
    if [ -z "${PROBE_GUARD:-}" ] || ! declare -F "$PROBE_GUARD" >/dev/null; then
      RUN_RC=126; RUN_OUT="refused: a privileged probe needs a PROBE_GUARD function"; return
    fi
    if ! "$PROBE_GUARD" "$@"; then
      RUN_RC=126; RUN_OUT="refused by the probe guard: ${GUARD_WHY:-no reason given}"; return
    fi
  fi
  f=$(mktemp "${TMPDIR:-/tmp}/probe.XXXXXX") || { RUN_RC=125; return; }
  rm -f "$f.diag"   # never inherit a record from an earlier call
  # The per-call diagnostic file is for ordinary probes only: a privileged probe
  # is one of three fixed read-only operations and its environment is not extended.
  # shellcheck disable=SC2086  # PROBE_PREFIX is a command (e.g. "sudo"), possibly empty
  if [ -n "${PROBE_PREFIX:-}" ]; then
    timeout -k 2 "$secs" ${PROBE_PREFIX:-} "$PROBE" "$@" > "$f" 2>&1 < /dev/null
  else
    E9P_PROBE_DIAG="$f.diag" timeout -k 2 "$secs" "$PROBE" "$@" > "$f" 2>&1 < /dev/null
  fi
  RUN_RC=$?
  RUN_OUT=$(cat "$f")
  [ -r "$f.diag" ] && RUN_DIAG=$(cat "$f.diag")
  rm -f "$f" "$f.diag"
}
RUN_RC=0; RUN_OUT=""; RUN_DIAG=""

# Fills ST_<n> for every path; returns 1 and sets ORACLE_WHY on failure.
take_state() { # prefix
  local i=0 p v
  for p in ${STATE_PATHS:-}; do
    v=$(snapshot "$p") || { ORACLE_WHY="cannot read state of $p"; return 1; }
    eval "$1_$i=\$v"
    i=$((i + 1))
  done
}

# failures of the test machine, not answers of the server
is_local_errno() {
  case $1 in EMFILE|ENFILE|ENOMEM|EINTR|EAGAIN|ENOBUFS|EFAULT) return 0;; esac
  return 1
}

is_disconnect_errno() {
  case $1 in
    ECONNRESET|ENOTCONN|EPIPE|ESTALE|ETIMEDOUT|EHOSTUNREACH|ENETDOWN|ENETUNREACH|ECONNABORTED|ECONNREFUSED|ESHUTDOWN) return 0;;
  esac
  return 1
}

# parse_probe OUTPUT RC -> R_STATUS R_STAGE R_ERRNO; ORACLE_WHY on rejection
parse_probe() {
  local out=$1 rc=$2 nlines
  R_STATUS=""; R_STAGE=""; R_ERRNO=""
  case $rc in
    4) ORACLE_WHY="the probe could not write its diagnostic record (exit 4)"; return 1;;
    124|137|143) ORACLE_WHY="TIMEOUT (rc=$rc): a timeout is not a refusal"; return 1;;
  esac
  if [ "$rc" -ge 128 ]; then
    ORACLE_WHY="probe died abnormally (rc=$rc, signal $((rc - 128)))"; return 1
  fi
  nlines=$(printf '%s\n' "$out" | grep -c '')
  if [ "$nlines" != 1 ]; then
    ORACLE_WHY="probe printed $nlines lines, not exactly one RESULT: ${out//$'\n'/ | }"; return 1
  fi
  # Exclusive grammars: an error line carries stage+errno and nothing about
  # byte counts; a short-write line carries stage+counts and no errno.
  local re_ok='^RESULT v1 status=ok$'
  local re_err='^RESULT v1 status=err stage=([a-z]+) errno=(E[A-Z0-9]+)$'
  local re_short='^RESULT v1 status=short stage=([a-z]+) wrote=([0-9]+) want=([0-9]+)$'
  if [[ $out =~ $re_ok ]]; then
    R_STATUS=ok
  elif [[ $out =~ $re_err ]]; then
    R_STATUS=err; R_STAGE=${BASH_REMATCH[1]}; R_ERRNO=${BASH_REMATCH[2]}
  elif [[ $out =~ $re_short ]]; then
    R_STATUS=short; R_STAGE=${BASH_REMATCH[1]}
  else
    ORACLE_WHY="malformed RESULT line (usage error or local failure): $out"; return 1
  fi
  case $R_STATUS:$rc in
    ok:0|err:1|short:3) ;;
    *) ORACLE_WHY="status=$R_STATUS disagrees with exit code $rc"; return 1;;
  esac
  case $R_STATUS in
    ok)    ORACLE_WHY="the operation SUCCEEDED: nothing was refused"; return 1;;
    short) ORACLE_WHY="short write ($out): not an errno refusal"; return 1;;
  esac
  return 0
}

# window evidence: rerror_in_window N0 N1 "T:text"
rerror_in_window() {
  local n0=$1 n1=$2 spec=$3 t text pat
  [ "$spec" = "-" ] && return 0
  if [ -z "${LOG:-}" ] || [ ! -r "$LOG" ]; then
    ORACLE_WHY="server log required for Rerror evidence but not readable (LOG='${LOG:-}')"; return 1
  fi
  t=${spec%%:*}; text=${spec#*:}
  case $t in '*') pat="-> Rerror \"$text\"";;          # any request type
             ''|*[!0-9]*) ORACLE_WHY="bad RERROR spec '$spec' (want T:text or *:text)"; return 1;;
             *) pat=" T$t -> Rerror \"$text\"";; esac
  # (an empty window must stay empty: sed prints line n0+1 for a range "N,M"
  # with M < N)
  if [ "$n1" -le "$n0" ] || ! sed -n "$((n0 + 1)),${n1}p" "$LOG" | grep -qF -- "$pat"; then
    ORACLE_WHY="the server logged no 'T$t -> Rerror \"$text\"' during the probe"; return 1
  fi
}

# Probe arguments as they may be recorded: the data a probe writes is replaced
# by its length (only "open ... DATA" and "wseq ... DATA" carry data).
redact_args() {
  local i=0 a out=()
  for a in "$@"; do
    i=$((i + 1))
    case "$1:$i" in
      open:4) out+=("<data $(printf '%s' "$a" | wc -c | tr -d ' ') bytes>");;
      wseq:5) out+=("<data $(wseq_len "$a") bytes>");;
      *) out+=("$a");;
    esac
  done
  printf '%s' "${out[*]}"
}

# Effective size in BYTES of a wseq DATA argument: "@N" and "@N:C" are N bytes,
# anything else is the literal bytes (not characters).
wseq_len() {
  local a=$1
  if [[ $a =~ ^@([0-9]+)(:[A-Za-z0-9])?$ ]]; then printf '%s' "$((10#${BASH_REMATCH[1]}))"
  else printf '%s' "$a" | wc -c | tr -d ' '; fi
}

DIAG_SEQ=0
TRUST_LOST=0; TRUST_WHY=""
EVIDENCE_BROKEN=0
CTL_PRE=(); CTL_POST=()
REC_EVID=""; REC_WIRE=""

# ---- H1: the mount may be touched only while SAFE holds ----------------------
# oracle_trust: 0 = go. Otherwise TRUST_LOST=1, the reason is in TRUST_WHY and
# ORACLE_ABORT_HOOK (a function name, optional) is told. No caller may continue
# a body after this returned non-zero.
oracle_abort() {
  [ -n "${ORACLE_ABORT_HOOK:-}" ] && declare -F "$ORACLE_ABORT_HOOK" >/dev/null && "$ORACLE_ABORT_HOOK" "$1"
  return 0
}
oracle_trust() {
  [ -n "${SAFE:-}" ] || return 0
  if ! $SAFE; then
    TRUST_LOST=1; TRUST_WHY=${SAFE_WHY:-ownership in doubt}
    return 1
  fi
  return 0
}

# Waits (bounded, 1 s) until the server log stops growing, so that a reply the
# server logs a moment after the client returned is inside the window.
log_settle() {
  local a b i=0 same=0
  a=$(log_count)
  while [ $i -lt 20 ] && [ $same -lt 2 ]; do
    sleep 0.05; b=$(log_count)
    if [ "$a" = "$b" ]; then same=$((same + 1)); else same=0; a=$b; fi
    i=$((i + 1))
  done
}

# ---- H2: the probe's DIAG record must be complete and consistent --------------
# evidence_wseq RC OUT DIAG wseq PATH FLAGS OFFSET DATA [fsync]
# 0 = complete and coherent with the arguments and with the RESULT line.
# Otherwise EVID_WHY says what is missing or inconsistent.
EVID_WHY=""
EVID_WRITE_RET=""; EVID_WANT=""
# shellcheck disable=SC2178,SC2128,SC2209  # the arrays are per-line DIAG fields; scalars share no names
evidence_wseq() {
  local rc=$1 out=$2 diag=$3 line n=0 i exp_rc exp_out wstep want offarg sync=0
  local -a S=() R=() E=() O=() W=()
  shift 3
  EVID_WHY=""; EVID_WRITE_RET=""; EVID_WANT=""
  offarg=$4; want=$(wseq_len "$5"); [ "${6:-}" = fsync ] && sync=1
  EVID_WANT=$want
  [ "$offarg" = "-" ] && wstep=write || wstep=pwrite
  if [ "$rc" = 4 ]; then EVID_WHY="the probe could not write its DIAG record"; return 1; fi
  if [ -z "$diag" ]; then EVID_WHY="no DIAG record was produced"; return 1; fi
  local re='^DIAG v1 step=([a-z]+) ret=(-?[0-9]+) errno=(-|E[A-Z0-9]+)( off=([0-9]+))?( want=([0-9]+))?$'
  while IFS= read -r line; do
    if ! [[ $line =~ $re ]]; then EVID_WHY="malformed DIAG line: $line"; return 1; fi
    S+=("${BASH_REMATCH[1]}"); R+=("${BASH_REMATCH[2]}"); E+=("${BASH_REMATCH[3]}")
    O+=("${BASH_REMATCH[5]}"); W+=("${BASH_REMATCH[7]}")
  done <<<"$diag"
  n=${#S[@]}
  for ((i = 0; i < n; i++)); do
    if { [ "${R[$i]}" -lt 0 ] && [ "${E[$i]}" = - ]; } || { [ "${R[$i]}" -ge 0 ] && [ "${E[$i]}" != - ]; }; then
      EVID_WHY="DIAG step ${S[$i]}: ret=${R[$i]} disagrees with errno=${E[$i]}"; return 1
    fi
  done
  [ "${S[0]}" = open ] || { EVID_WHY="the DIAG record does not start with open (${S[0]})"; return 1; }
  if [ "${R[0]}" -lt 0 ]; then
    [ "$n" = 1 ] || { EVID_WHY="DIAG continues after a failed open ($n lines)"; return 1; }
    exp_rc=1; exp_out="RESULT v1 status=err stage=open errno=${E[0]}"
  else
    local -a seq=(open "$wstep" fstat); [ $sync = 1 ] && seq+=(fsync); seq+=(close)
    if [ "$n" != "${#seq[@]}" ]; then
      EVID_WHY="DIAG has $n lines, ${#seq[@]} expected (${seq[*]}): $(printf '%s ' "${S[@]}")"; return 1
    fi
    for ((i = 0; i < n; i++)); do
      [ "${S[$i]}" = "${seq[$i]}" ] || { EVID_WHY="DIAG line $((i + 1)) is ${S[$i]}, expected ${seq[$i]}"; return 1; }
    done
    if [ "${W[1]}" != "$want" ]; then
      EVID_WHY="DIAG records want=${W[1]:-<none>} for the write, the arguments mean $want bytes"; return 1
    fi
    if [ "$wstep" = pwrite ]; then
      if [ -z "${O[1]}" ] || [ $((10#${O[1]})) != $((10#$offarg)) ]; then
        EVID_WHY="DIAG records off=${O[1]:-<none>}, the arguments ask for $offarg"; return 1
      fi
    elif [ -n "${O[1]}" ]; then
      EVID_WHY="DIAG records an offset for a plain write()"; return 1
    fi
    for ((i = 0; i < n; i++)); do
      [ "$i" = 1 ] && continue
      if [ -n "${O[$i]}${W[$i]}" ]; then EVID_WHY="DIAG step ${S[$i]} carries off/want fields"; return 1; fi
    done
    if [ "${R[1]}" -gt "$want" ]; then EVID_WHY="the write returned ${R[1]}, more than the $want requested"; return 1; fi
    if [ "${R[1]}" -lt -1 ]; then EVID_WHY="the write returned ${R[1]}"; return 1; fi
    EVID_WRITE_RET=${R[1]}
    # what the RESULT line must say: the first thing that went wrong, in call order
    exp_rc=0; exp_out="RESULT v1 status=ok"
    if [ "${R[1]}" -lt 0 ]; then exp_rc=1; exp_out="RESULT v1 status=err stage=$wstep errno=${E[1]}"
    elif [ "${R[1]}" != "$want" ]; then exp_rc=3; exp_out="RESULT v1 status=short stage=$wstep wrote=${R[1]} want=$want"
    else
      for ((i = 2; i < n; i++)); do
        if [ "${R[$i]}" -lt 0 ]; then exp_rc=1; exp_out="RESULT v1 status=err stage=${S[$i]} errno=${E[$i]}"; break; fi
      done
    fi
  fi
  if [ "$rc" != "$exp_rc" ] || [ "$out" != "$exp_out" ]; then
    EVID_WHY="the RESULT line (rc=$rc: $out) does not match the DIAG record (expected rc=$exp_rc: $exp_out)"; return 1
  fi
  return 0
}

# ---- H3: wire correlation inside the probe's window ----------------------------
# wire_check N0 N1 EXPECT OFFSET LEN
#   EXPECT  "accept" (every segment answered Rwrite with rcount == count, total
#           == LEN) or "T:text" (the FIRST segment answered Rerror "text").
# Needs WIRE_IOUNIT (largest legal Twrite count: negotiated msize - 24); fails
# closed without it. WIRE_WHY (reason) and WIRE_NOTE (segment list) are set.
WIRE_WHY=""; WIRE_NOTE=""
wire_check() {
  local n0=$1 n1=$2 expect=$3 off0=$4 len=$5 line peer="" openfid="" opened=0 k m=0 sum=0 iu=${WIRE_IOUNIT:-0}
  local -a so=() sc=() sk=() st=() sg=()
  local re='^\[[0-9.]+\] +([^ ]+) T([0-9]+) -> (Rerror "(.*)"|R([0-9]+) \(([0-9]+) bytes\))( \[tag=([0-9]+)( fid=([0-9]+))?( off=([0-9]+) count=([0-9]+))?( rcount=([0-9]+))?\])?$'
  local ty tag fid off cnt rc_ kind txt
  WIRE_WHY=""; WIRE_NOTE=""
  if ! [[ $iu =~ ^[0-9]+$ ]] || [ "$iu" -lt 1 ]; then WIRE_WHY="WIRE_IOUNIT is not set: cannot judge segment sizes"; return 1; fi
  if [ -z "${LOG:-}" ] || [ ! -r "$LOG" ]; then WIRE_WHY="server log required but not readable (LOG='${LOG:-}')"; return 1; fi
  if [ "$n1" -le "$n0" ]; then WIRE_WHY="the probe's log window is empty"; return 1; fi
  while IFS= read -r line; do
    if ! [[ $line =~ $re ]]; then WIRE_WHY="unrecognised line in the window (connection event or foreign traffic): $line"; return 1; fi
    if [ -z "$peer" ]; then peer=${BASH_REMATCH[1]}; fi
    if [ -n "${SESSION_PEER:-}" ] && [ "${BASH_REMATCH[1]}" != "$SESSION_PEER" ]; then
      WIRE_WHY="connection ${BASH_REMATCH[1]} is not the connection of the mount ($SESSION_PEER)"; return 1; fi
    if [ "${BASH_REMATCH[1]}" != "$peer" ]; then WIRE_WHY="more than one connection in the window ($peer, ${BASH_REMATCH[1]})"; return 1; fi
    ty=${BASH_REMATCH[2]}; txt=${BASH_REMATCH[4]}
    tag=${BASH_REMATCH[8]}; fid=${BASH_REMATCH[10]}; off=${BASH_REMATCH[12]}; cnt=${BASH_REMATCH[13]}; rc_=${BASH_REMATCH[15]}
    if [[ ${BASH_REMATCH[3]} == Rerror* ]]; then kind=err; else kind=ok; fi
    case $ty in
      112) if [ "$kind" = err ]; then WIRE_WHY="the open of this probe was refused: $txt"; return 1; fi
           [ -n "$fid" ] || { WIRE_WHY="Topen without a fid in the log"; return 1; }
           openfid=$fid; opened=1;;
      120) [ "$fid" = "$openfid" ] && openfid="";;
      118) [ -n "$tag" ] && [ -n "$fid" ] && [ -n "$off" ] && [ -n "$cnt" ] || { WIRE_WHY="a Twrite line lacks tag, fid, offset or count: $line"; return 1; }
           if [ "$tag" = 65535 ]; then WIRE_WHY="a Twrite carries NOTAG"; return 1; fi
           if [ -z "$openfid" ] || [ "$fid" != "$openfid" ]; then
             WIRE_WHY="Twrite on fid $fid, which this probe did not open (open fid: ${openfid:-none}); a fid number alone is not proof"; return 1; fi
           so+=("$off"); sc+=("$cnt"); sk+=("$kind"); st+=("$txt"); sg+=("$rc_");;
    esac
  done < <(sed -n "$((n0 + 1)),${n1}p" "$LOG")
  [ "$opened" = 1 ] || { WIRE_WHY="no open of the probe's file inside the window"; return 1; }
  m=${#so[@]}
  [ "$m" -ge 1 ] || { WIRE_WHY="no Twrite inside the probe's window"; return 1; }
  [ "$((10#${so[0]}))" = "$((10#$off0))" ] || { WIRE_WHY="first Twrite at offset ${so[0]}, the probe asked for $off0"; return 1; }
  for ((k = 0; k < m; k++)); do
    WIRE_NOTE="${WIRE_NOTE}${WIRE_NOTE:+; }seg$((k + 1)): off=${so[$k]} count=${sc[$k]} ${sk[$k]}${st[$k]:+ \"${st[$k]}\"}${sg[$k]:+ rcount=${sg[$k]}}"
    if [ "${sc[$k]}" -lt 1 ] || [ "${sc[$k]}" -gt "$iu" ]; then WIRE_WHY="segment $((k + 1)) count ${sc[$k]} is outside 1..$iu (iounit)"; return 1; fi
    if [ "$k" -gt 0 ] && [ "$((10#${so[$k]}))" != $((10#${so[$((k - 1))]} + sc[k - 1])) ]; then
      WIRE_WHY="segment $((k + 1)) at offset ${so[$k]} is not contiguous with the previous one"; return 1; fi
    sum=$((sum + sc[k]))
  done
  if [ "$sum" -gt "$len" ]; then WIRE_WHY="segments carry $sum bytes, the probe wrote $len"; return 1; fi
  if [ "$len" -le "$iu" ] && [ "${sc[0]}" != "$len" ]; then WIRE_WHY="a $len-byte write travelled as ${sc[0]} bytes in its first segment"; return 1; fi
  if [ "$expect" = accept ]; then
    for ((k = 0; k < m; k++)); do
      [ "${sk[$k]}" = ok ] || { WIRE_WHY="segment $((k + 1)) was refused (${st[$k]}), the write had to be accepted"; return 1; }
      [ "${sg[$k]}" = "${sc[$k]}" ] || { WIRE_WHY="segment $((k + 1)) count ${sc[$k]} but Rwrite rcount=${sg[$k]:-<none>}"; return 1; }
    done
    [ "$sum" = "$len" ] || { WIRE_WHY="the server accepted $sum of $len bytes"; return 1; }
  else
    local t=${expect%%:*} text=${expect#*:}
    case $t in 118|'*') ;; *) WIRE_WHY="spec '$expect' is not about a Twrite"; return 1;; esac
    [ "${sk[0]}" = err ] || { WIRE_WHY="the first segment was not refused (it was answered Rwrite)"; return 1; }
    [ "${st[0]}" = "$text" ] || { WIRE_WHY="the first segment's Rerror says \"${st[0]}\", wanted \"$text\""; return 1; }
    [ "$m" -gt 1 ] && WIRE_NOTE="$WIRE_NOTE; $((m - 1)) further segment(s) after the refusal (recorded, not judged)"
  fi
  return 0
}

# ---- per-case records ----------------------------------------------------------
# oracle_record DESC N0 N1 "VERDICTS" PROBE_ARGS... : best effort for the file
# itself, but its failure is reported to the caller (return 1) so that the
# case can become inconclusive.
oracle_record() {
  local d=$1 n0=$2 n1=$3 v=$4 f slug i=0 p w
  shift 4
  [ -n "${DIAG_DIR:-}" ] && [ -d "$DIAG_DIR" ] || return 0
  DIAG_SEQ=$((DIAG_SEQ + 1))
  slug=$(printf '%s' "$d" | tr -c 'A-Za-z0-9' '_' | cut -c1-40)
  f=$(printf '%s/%03d-%s.txt' "$DIAG_DIR" "$DIAG_SEQ" "$slug")
  {
    echo "case:       $d"
    echo "probe args: $(redact_args "$@")"
    echo "probe rc:   ${REC_RC:-?}"
    echo "probe out:  ${REC_OUT//$'\n'/ | }"
    echo "probe diag: (one line per system call; ret = value returned, errno only if ret < 0)"
    if [ -n "${REC_DIAG:-}" ]; then printf '%s\n' "$REC_DIAG" | sed 's/^/  /'; else echo "  (none)"; fi
    echo "log window: lines $((n0 + 1))..$n1 of ${LOG:-<no log>} (complete, not shortened)"
    if [ -n "${LOG:-}" ] && [ -r "$LOG" ] && [ "$n1" -gt "$n0" ]; then
      sed -n "$((n0 + 1)),${n1}p" "$LOG" | sed 's/^/  /'
    fi
    [ -n "${REC_WIRE:-}" ] && echo "wire:       $REC_WIRE   (what the server built as replies; not proof of delivery to the process)"
    for p in ${STATE_PATHS:-}; do
      eval "w=\${PRE_$i-<not taken>}"; echo "state before: $p: ${w:-<not taken>}"
      eval "w=\${POST_$i-<not taken>}"; echo "state after:  $p: ${w:-<not taken>}"
      i=$((i + 1))
    done
    [ -n "${REC_EVID:-}" ] && echo "evidence:   $REC_EVID"
    echo "verdicts:   $v"
  } 2>/dev/null > "$f" || return 1
  return 0
}

# Starts a case: every field of the previous one is gone.
oracle_case_reset() {
  local i=0 p
  ORACLE_WHY=""; REC_RC=""; REC_OUT=""; REC_DIAG=""; REC_EVID=""; REC_WIRE=""
  EVID_WHY=""; WIRE_WHY=""; WIRE_NOTE=""; EVID_WRITE_RET=""; EVID_WANT=""
  R_STATUS=""; R_STAGE=""; R_ERRNO=""
  RUN_RC=0; RUN_OUT=""; RUN_DIAG=""
  for p in ${STATE_PATHS:-}; do
    eval "PRE_$i='<not taken>'; POST_$i='<not taken>'"
    i=$((i + 1))
  done
}

# Runs one precondition/postcondition command (CTL_*). 0 = holds.
ctl_run() { # NAME ARRAY-COPY... ; sets ORACLE_WHY
  [ $# -gt 0 ] || return 0
  CTL_WHY=""
  if ! "$@"; then ORACLE_WHY="${CTL_WHY:-$1 failed}"; return 1; fi
  return 0
}

# A case that could not be judged: it fails, and the body must stop.
oracle_inconclusive() { # DESC WHY
  EVIDENCE_BROKEN=1
  bad "$1" "INCONCLUSIVE: $2"
  oracle_abort "evidence is incomplete or inconsistent ($1: $2)"
}

# Shared body. $1 = expect|observe ; the rest is documented above.
oracle_run() {
  local mode=$1 d=$2 want_stage=$3 want_errno=$4 spec=$5 n0 n1 ev0 ev1 rc out i p v w
  local cv=PASS cw="" pv=PASS pw="" sv=PASS sw="" client_ok=1 vt arc aout evid="n/a" is_wseq=0
  local -a pre=() post=()
  shift 5
  pre=("${CTL_PRE[@]+"${CTL_PRE[@]}"}"); post=("${CTL_POST[@]+"${CTL_POST[@]}"}")
  CTL_PRE=(); CTL_POST=()
  [ "$1" = wseq ] && is_wseq=1
  oracle_case_reset
  # H1: nothing is done to the mount unless it is still exactly ours
  if ! oracle_trust; then
    bad "$d" "precondition: trust in the mount was lost ($TRUST_WHY); nothing was done"
    oracle_abort "trust in the mount was lost before '$d': $TRUST_WHY"; return 1
  fi
  ev0=$(log_events)
  if [ -n "${ALIVE:-}" ] && ! $ALIVE; then
    bad "$d" "precondition: the session is not functional before the probe"; return 1
  fi
  if [ ${#pre[@]} -gt 0 ] && ! ctl_run "${pre[@]}"; then
    bad "$d" "precondition: $ORACLE_WHY"; return 1; fi
  take_state PRE || { bad "$d" "precondition: $ORACLE_WHY"; return 1; }
  # the interval between the checks above and the probe is as short as it can be
  if ! oracle_trust; then
    bad "$d" "precondition: trust in the mount was lost ($TRUST_WHY); the probe was not run"
    oracle_abort "trust in the mount was lost before the probe of '$d': $TRUST_WHY"; return 1
  fi
  n0=$(log_count)
  run_probe "${PROBE_TIMEOUT:-30}" "$@"; out=$RUN_OUT; rc=$RUN_RC
  [ $is_wseq = 1 ] && log_settle
  n1=$(log_count)
  REC_RC=$rc; REC_OUT=$out; REC_DIAG=$RUN_DIAG

  # ---- evidence: the probe's own record (H2)
  if [ $is_wseq = 1 ]; then
    if evidence_wseq "$rc" "$out" "$RUN_DIAG" "$@"; then evid=OK; REC_EVID="complete and consistent"
    else evid=INCOMPLETE; REC_EVID="INCOMPLETE: $EVID_WHY"; fi
  fi

  # ---- client verdict: what the process saw
  if ! parse_probe "$out" "$rc"; then
    cv=FAIL; cw=$ORACLE_WHY; client_ok=0
  elif [ "$R_STAGE" != "$want_stage" ]; then
    cv=FAIL; cw="failed at stage '$R_STAGE', wanted '$want_stage' ($out)"; client_ok=0
  elif is_disconnect_errno "$R_ERRNO" && [ "$R_ERRNO" != "$want_errno" ]; then
    cv=FAIL; cw="transport failure $R_ERRNO at stage $R_STAGE"; client_ok=0
  elif is_local_errno "$R_ERRNO" && [ "$R_ERRNO" != "$want_errno" ]; then
    cv=FAIL; cw="local/resource failure $R_ERRNO at stage $R_STAGE: not an answer of the server"; client_ok=0
  elif [ "$mode" = expect ] && [ "$R_ERRNO" != "$want_errno" ]; then
    cv=FAIL; cw="got $R_ERRNO, want $want_errno ($out)"; client_ok=0
  fi

  # ---- protocol verdict: what the server answered, inside the probe's window
  if [ "$spec" = "-" ]; then
    pv="n/a"
  elif [ $is_wseq = 1 ]; then
    local woff=$4 wl; wl=$(wseq_len "$5"); [ "$woff" = "-" ] && woff=0
    if wire_check "$n0" "$n1" "$spec" "$woff" "$wl"; then REC_WIRE=$WIRE_NOTE
    else pv=FAIL; pw=$WIRE_WHY; REC_WIRE="${WIRE_NOTE:+$WIRE_NOTE; }NOT CORRELATED: $WIRE_WHY"; fi
  elif ! rerror_in_window "$n0" "$n1" "$spec"; then
    pv=FAIL; pw=$ORACLE_WHY
  fi

  # ---- state verdict: integrity, only when it is safe to touch the mount again
  if ! oracle_trust; then
    sv=SKIPPED; sw="not safe to touch the mount again ($TRUST_WHY); no further operation was made"
  else
    if [ -n "${ALIVE:-}" ] && ! $ALIVE; then
      sv=FAIL
      if [ "$client_ok" = 1 ]; then sw="refused as wanted ($R_ERRNO) but the session no longer works"
      else sw="the session no longer works"; fi
    fi
    if take_state POST; then
      i=0
      for p in ${STATE_PATHS:-}; do
        eval "v=\$PRE_$i; w=\$POST_$i"
        if [ "$v" != "$w" ]; then
          sv=FAIL; sw="${sw:+$sw; }state of $p changed by a refused operation: $v -> $w"
        fi
        i=$((i + 1))
      done
    else
      sv=FAIL; sw="${sw:+$sw; }after the refusal: $ORACLE_WHY"
    fi
    if [ ${#post[@]} -gt 0 ] && ! ctl_run "${post[@]}"; then
      sv=FAIL; sw="${sw:+$sw; }after the refusal: $ORACLE_WHY"; fi
    for p in ${ABSENT_PATHS:-}; do
      if ! oracle_trust; then sv=SKIPPED; sw="${sw:+$sw; }not safe to touch the mount again ($TRUST_WHY)"; break; fi
      run_probe "${BOUND:-15}" stat "$p"; arc=$RUN_RC; aout=$RUN_OUT
      if [ "$arc" != 1 ] || [ "$aout" != "RESULT v1 status=err stage=stat errno=ENOENT" ]; then
        sv=FAIL; sw="${sw:+$sw; }$p should not exist after the refusal (probe: rc=$arc $aout)"
      fi
    done
    # Judged LAST, after every read above: lines those reads wrote lie beyond
    # n1 and must not be mistaken for the probe's own evidence.
    ev1=$(log_events)
    if [ "$ev0" != "$ev1" ]; then
      sv=FAIL; sw="${sw:+$sw; }connection changed (admit/close in the server log) between the first and last check"
    fi
  fi

  vt="client=$cv protocol=$pv state=$sv"
  [ "$evid" != "n/a" ] && vt="$vt evidence=$evid"
  if ! oracle_record "$d" "$n0" "$n1" "$vt" "$@"; then
    EVIDENCE_BROKEN=1; evid=INCOMPLETE; REC_EVID="the record file could not be written"
  fi
  if [ "$evid" = INCOMPLETE ]; then
    oracle_inconclusive "$d" "${EVID_WHY:-$REC_EVID}; $vt${cw:+; client: $cw}${pw:+; protocol: $pw}${sw:+; state: $sw}"
    return 1
  fi
  if [ "$sv" = SKIPPED ]; then
    bad "$d" "$vt${cw:+; client: $cw}${pw:+; protocol: $pw}${sw:+; state: $sw}"
    oracle_abort "trust in the mount was lost during '$d': $TRUST_WHY"; return 1
  fi
  if [ "$cv" != PASS ] || [ "$pv" = FAIL ] || [ "$sv" != PASS ]; then
    bad "$d" "$vt${cw:+; client: $cw}${pw:+; protocol: $pw}${sw:+; state: $sw}"
    return 1
  fi
  if [ "$mode" = expect ]; then
    ok "$d  (stage=$R_STAGE errno=$R_ERRNO${spec:+, server: $spec}; $vt)"
  else
    ok "$d  (OBSERVED, not judged: stage=$R_STAGE errno=$R_ERRNO${spec:+; server: $spec}; $vt)"
  fi
}

expect_errno()  { local d=$1 st=$2 en=$3 sp=$4; shift 4; oracle_run expect  "$d" "$st" "$en" "$sp" "$@"; }
observe_errno() { local d=$1 st=$2 sp=$3; shift 3;         oracle_run observe "$d" "$st" ""    "$sp" "$@"; }

# expect_write_ok DESC wseq PATH FLAGS OFFSET DATA [fsync]
# A control: the write must be ACCEPTED, with proof from every side:
#   client    RESULT ok, rc 0, the write returned every requested byte, and every
#             later call (fstat, fsync, close) succeeded;
#   protocol  the Twrite segments (see wire_check "accept"): same connection, an
#             open fid of this probe, contiguous offsets, rcount == count, total
#             == the bytes asked;
#   state     CTL_PRE held before, CTL_POST holds after (content/size/hash the
#             caller can compute independently), session alive, SAFE, same
#             connection.
#   evidence  the DIAG record is complete and coherent.
expect_write_ok() {
  local d=$1 n0 n1 ev0 ev1 rc out cv=PASS cw="" pv=PASS pw="" sv=PASS sw="" evid=OK woff wl vt
  local -a pre=() post=()
  shift
  pre=("${CTL_PRE[@]+"${CTL_PRE[@]}"}"); post=("${CTL_POST[@]+"${CTL_POST[@]}"}")
  CTL_PRE=(); CTL_POST=()
  oracle_case_reset
  if [ "$1" != wseq ]; then bad "$d" "expect_write_ok needs a wseq probe"; return 1; fi
  if ! oracle_trust; then
    bad "$d" "precondition: trust in the mount was lost ($TRUST_WHY); nothing was done"
    oracle_abort "trust in the mount was lost before '$d': $TRUST_WHY"; return 1
  fi
  ev0=$(log_events)
  if [ -n "${ALIVE:-}" ] && ! $ALIVE; then bad "$d" "precondition: the session is not functional before the probe"; return 1; fi
  if [ ${#pre[@]} -gt 0 ] && ! ctl_run "${pre[@]}"; then bad "$d" "precondition: $ORACLE_WHY"; return 1; fi
  take_state PRE || { bad "$d" "precondition: $ORACLE_WHY"; return 1; }
  if ! oracle_trust; then
    bad "$d" "precondition: trust in the mount was lost ($TRUST_WHY); the probe was not run"
    oracle_abort "trust in the mount was lost before the probe of '$d': $TRUST_WHY"; return 1
  fi
  n0=$(log_count)
  run_probe "${PROBE_TIMEOUT:-30}" "$@"; out=$RUN_OUT; rc=$RUN_RC
  log_settle
  n1=$(log_count)
  REC_RC=$rc; REC_OUT=$out; REC_DIAG=$RUN_DIAG
  if evidence_wseq "$rc" "$out" "$RUN_DIAG" "$@"; then REC_EVID="complete and consistent"
  else evid=INCOMPLETE; REC_EVID="INCOMPLETE: $EVID_WHY"; fi
  # client
  if [ "$rc" != 0 ] || [ "$out" != "RESULT v1 status=ok" ]; then
    cv=FAIL; cw="rc=$rc ${out//$'\n'/ | }"
  elif [ "$evid" = OK ] && [ "$EVID_WRITE_RET" != "$EVID_WANT" ]; then
    cv=FAIL; cw="the write returned $EVID_WRITE_RET of $EVID_WANT bytes"
  fi
  # protocol
  woff=$4; wl=$(wseq_len "$5"); [ "$woff" = "-" ] && woff=0
  if wire_check "$n0" "$n1" accept "$woff" "$wl"; then REC_WIRE=$WIRE_NOTE
  else pv=FAIL; pw=$WIRE_WHY; REC_WIRE="${WIRE_NOTE:+$WIRE_NOTE; }NOT CORRELATED: $WIRE_WHY"; fi
  # state
  if ! oracle_trust; then
    sv=SKIPPED; sw="not safe to touch the mount again ($TRUST_WHY); no further operation was made"
  else
    if [ -n "${ALIVE:-}" ] && ! $ALIVE; then sv=FAIL; sw="the session no longer works"; fi
    if take_state POST; then :; else sv=FAIL; sw="${sw:+$sw; }after the write: $ORACLE_WHY"; fi
    if [ ${#post[@]} -gt 0 ] && ! ctl_run "${post[@]}"; then
      sv=FAIL; sw="${sw:+$sw; }the write did not leave the expected data: $ORACLE_WHY"; fi
    ev1=$(log_events)
    if [ "$ev0" != "$ev1" ]; then sv=FAIL; sw="${sw:+$sw; }connection changed (admit/close in the server log)"; fi
  fi
  vt="client=$cv protocol=$pv state=$sv evidence=$evid"
  if ! oracle_record "$d" "$n0" "$n1" "$vt" "$@"; then
    evid=INCOMPLETE; REC_EVID="the record file could not be written"
  fi
  if [ "$evid" = INCOMPLETE ]; then
    oracle_inconclusive "$d" "${EVID_WHY:-$REC_EVID}; $vt${cw:+; client: $cw}${pw:+; protocol: $pw}${sw:+; state: $sw}"
    return 1
  fi
  if [ "$sv" = SKIPPED ]; then
    bad "$d" "$vt${cw:+; client: $cw}${pw:+; protocol: $pw}${sw:+; state: $sw}"
    oracle_abort "trust in the mount was lost during '$d': $TRUST_WHY"; return 1
  fi
  if [ "$cv" != PASS ] || [ "$pv" != PASS ] || [ "$sv" != PASS ]; then
    bad "$d" "$vt${cw:+; client: $cw}${pw:+; protocol: $pw}${sw:+; state: $sw}"
    return 1
  fi
  ok "$d  (write accepted: $WIRE_NOTE; $vt)"
}
