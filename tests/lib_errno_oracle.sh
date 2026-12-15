# SPDX-License-Identifier: MIT
# shellcheck shell=bash
# shellcheck disable=SC2034,SC2178,SC2128,SC2179  # globals read by callers; per-line arrays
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
  oracle_trust || { ORACLE_WHY="trust in the mount was lost between two reads ($TRUST_WHY)"; return 1; }
  sum=$(bounded sha256sum -- "$1" 2>/dev/null) || return 1
  printf '%s sha=%s' "$sz" "${sum%% *}"
}

# run_probe SECONDS ARGS... : sets RUN_OUT and RUN_RC (no subshell). The output
# goes to a FILE, not a pipe: a grandchild that outlives the probe (and ignores
# TERM/KILL of its group) would keep a pipe open and make the caller wait for
# it; with a file the wait ends when the probe itself is gone. (Found on CI.)
run_probe() {
  local secs=$1 f d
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
  # A private directory per call: the output and the DIAG file are created inside
  # it by this call alone (mktemp only reserves a name for ONE file, not for a
  # sibling). Anything already there is removed, and a removal that fails is an
  # error, not a silent inheritance of an earlier record (audit M002-J).
  d=$(mktemp -d "${TMPDIR:-/tmp}/probe.XXXXXX") || { RUN_RC=125; RUN_OUT="cannot create a private directory for the probe"; return; }
  f=$d/out
  if [ -e "$d/diag" ] || [ -L "$d/diag" ]; then
    rm -rf -- "$d/diag" 2>/dev/null
    if [ -e "$d/diag" ] || [ -L "$d/diag" ]; then
      RUN_RC=125; RUN_OUT="a DIAG file already existed and could not be removed"; rm -rf -- "$d" 2>/dev/null; return
    fi
  fi
  # The per-call diagnostic file is for ordinary probes only: a privileged probe
  # is one of three fixed read-only operations and its environment is not extended.
  # shellcheck disable=SC2086  # PROBE_PREFIX is a command (e.g. "sudo"), possibly empty
  if [ -n "${PROBE_PREFIX:-}" ]; then
    timeout -k 2 "$secs" ${PROBE_PREFIX:-} "$PROBE" "$@" > "$f" 2>&1 < /dev/null
  else
    E9P_PROBE_DIAG="$d/diag" timeout -k 2 "$secs" "$PROBE" "$@" > "$f" 2>&1 < /dev/null
  fi
  RUN_RC=$?
  RUN_OUT=$(cat "$f")
  [ -r "$d/diag" ] && RUN_DIAG=$(cat "$d/diag")
  rm -rf -- "$d"
}
RUN_RC=0; RUN_OUT=""; RUN_DIAG=""

# Fills ST_<n> for every path; returns 1 and sets ORACLE_WHY on failure.
take_state() { # prefix
  local i=0 p v
  for p in ${STATE_PATHS:-}; do
    v=$(snapshot "$p") || {
      # snapshot runs in a subshell: ask again, in this shell, whether trust is why it failed
      if oracle_trust; then ORACLE_WHY="cannot read state of $p"
      else ORACLE_WHY="trust in the mount was lost while reading the state of $p ($TRUST_WHY)"; fi
      return 1; }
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
  if [ "${R[0]}" -lt -1 ]; then EVID_WHY="DIAG open returned ${R[0]}"; return 1; fi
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
    # fstat, fsync and close can only return 0 or -1; open at least -1
    for ((i = 0; i < n; i++)); do
      case ${S[$i]} in fstat|fsync|close) case ${R[$i]} in 0|-1) ;; *) EVID_WHY="DIAG step ${S[$i]} returned ${R[$i]}, which that call cannot return"; return 1;; esac;; esac
    done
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
#           == LEN) or "T:text" (the FIRST segment answered Rerror "text"; any
#           further segment must be refused with the same text).
# Needs WIRE_IOUNIT (largest legal Twrite count: negotiated msize - 24); fails
# closed without it. Return: 0 consistent; 1 a definite contradiction (WIRE_WHY);
# 2 AMBIGUOUS: the lines cannot be attributed to this call with certainty (several
# opens, a fid that changed or was clunked between fragments, an unusual first
# segment). Ambiguity is never success: the caller makes the case inconclusive.
# The segmentation itself is not imposed: any contiguous split within the iounit
# is accepted; tags are not assumed unique. WIRE_NOTE lists the segments.
WIRE_WHY=""; WIRE_NOTE=""
# Reply type must be T+1 or Rerror (107): 9P2000 message pairs.
wire_pair_ok() { # T R
  case $1 in
    100|102|104|108|110|112|114|116|118|120|122|124|126) [ "$2" = 107 ] || [ "$2" = $(($1 + 1)) ];;
    *) return 1;;
  esac
}
wire_check() {
  local n0=$1 n1=$2 expect=$3 off0=$4 len=$5 line peer="" k m=0 sum=0 iu=${WIRE_IOUNIT:-0} amb="" nopen=0
  local -a so=() sc=() sk=() st=() sg=() sf=() opens=()
  local -A isopen=()
  local re='^\[[0-9.]+\] +([^ ]+) T([0-9]+) -> (Rerror "(.*)"|R([0-9]+) \(([0-9]+) bytes\))( \[tag=([0-9]+)( fid=([0-9]+))?( off=([0-9]+) count=([0-9]+))?( rcount=([0-9]+))?\])?$'
  local ty tag fid off cnt rc_ kind txt rt rb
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
    ty=${BASH_REMATCH[2]}; txt=${BASH_REMATCH[4]}; rt=${BASH_REMATCH[5]}; rb=${BASH_REMATCH[6]}
    tag=${BASH_REMATCH[8]}; fid=${BASH_REMATCH[10]}; off=${BASH_REMATCH[12]}; cnt=${BASH_REMATCH[13]}; rc_=${BASH_REMATCH[15]}
    if [[ ${BASH_REMATCH[3]} == Rerror* ]]; then kind=err; rt=107; else kind=ok; fi
    # every exchange, also the intermediate ones, must be a coherent T/R pair
    if ! wire_pair_ok "$ty" "$rt"; then WIRE_WHY="T$ty was answered with R$rt, which is not its reply: $line"; return 1; fi
    if [ "$kind" = ok ]; then
      case $ty in
        112) [ "$rb" = 24 ] || { WIRE_WHY="an Ropen of $rb bytes (expected 24): $line"; return 1; };;
        118) [ "$rb" = 11 ] || { WIRE_WHY="an Rwrite of $rb bytes (expected 11): $line"; return 1; };;
        120) [ "$rb" = 7 ] || { WIRE_WHY="an Rclunk of $rb bytes (expected 7): $line"; return 1; };;
      esac
    fi
    case $ty in
      112) if [ "$kind" = err ]; then WIRE_WHY="the open of this probe was refused: $txt"; return 1; fi
           [ -n "$fid" ] || { WIRE_WHY="Topen without a fid in the log"; return 1; }
           opens+=("$fid"); nopen=$((nopen + 1)); isopen[$fid]=1;;
      120) [ -n "$fid" ] && [ "$kind" = ok ] && unset "isopen[$fid]";;
      118) [ -n "$tag" ] && [ -n "$fid" ] && [ -n "$off" ] && [ -n "$cnt" ] || { WIRE_WHY="a Twrite line lacks tag, fid, offset or count: $line"; return 1; }
           if [ "$tag" = 65535 ]; then WIRE_WHY="a Twrite carries NOTAG"; return 1; fi
           if [ -z "${isopen[$fid]:-}" ]; then
             WIRE_WHY="Twrite on fid $fid, which this probe did not open or had already clunked (opened: ${opens[*]:-none}); a fid number alone is not proof"; return 1; fi
           so+=("$off"); sc+=("$cnt"); sk+=("$kind"); st+=("$txt"); sg+=("$rc_"); sf+=("$fid");;
    esac
  done < <(sed -n "$((n0 + 1)),${n1}p" "$LOG")
  [ "$nopen" -ge 1 ] || { WIRE_WHY="Twrite on a fid that this probe did not open: no open inside the window"; return 1; }
  m=${#so[@]}
  [ "$m" -ge 1 ] || { WIRE_WHY="no Twrite inside the probe's window"; return 1; }
  [ "$((10#${so[0]}))" = "$((10#$off0))" ] || { WIRE_WHY="first Twrite at offset ${so[0]}, the probe asked for $off0"; return 1; }
  for ((k = 0; k < m; k++)); do
    WIRE_NOTE="${WIRE_NOTE}${WIRE_NOTE:+; }seg$((k + 1)): fid=${sf[$k]} off=${so[$k]} count=${sc[$k]} ${sk[$k]}${st[$k]:+ \"${st[$k]}\"}${sg[$k]:+ rcount=${sg[$k]}}"
    if [ "${sc[$k]}" -lt 1 ] || [ "${sc[$k]}" -gt "$iu" ]; then WIRE_WHY="segment $((k + 1)) count ${sc[$k]} is outside 1..$iu (iounit)"; return 1; fi
    if [ "$k" -gt 0 ] && [ "$((10#${so[$k]}))" != $((10#${so[$((k - 1))]} + sc[k - 1])) ]; then
      WIRE_WHY="segment $((k + 1)) at offset ${so[$k]} is not contiguous with the previous one"; return 1; fi
    sum=$((sum + sc[k]))
  done
  if [ "$sum" -gt "$len" ]; then WIRE_WHY="segments carry $sum bytes, the probe wrote $len"; return 1; fi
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
    for ((k = 1; k < m; k++)); do
      [ "${sk[$k]}" = err ] || { WIRE_WHY="segment $((k + 1)) was accepted (Rwrite) after a refusal of the same write: contradictory replies"; return 1; }
      [ "${st[$k]}" = "$text" ] || { WIRE_WHY="segment $((k + 1)) says \"${st[$k]}\" after a refusal with \"$text\": divergent errors"; return 1; }
    done
    [ "$m" -gt 1 ] && WIRE_NOTE="$WIRE_NOTE; $((m - 1)) further segment(s) after the refusal, all refused alike (recorded)"
  fi
  # ---- attribution: what cannot be tied to ONE open fid for the whole call is ambiguous
  if [ "$nopen" -gt 1 ]; then amb="more than one open (fids ${opens[*]}) inside the window: the fragments cannot be attributed to one call"; fi
  for ((k = 1; k < m; k++)); do
    [ "${sf[$k]}" = "${sf[0]}" ] || amb="${amb:+$amb; }the fragments use different fids (${sf[0]}, ${sf[$k]})"
  done
  if [ "$expect" != accept ]; then
    local first=$len; [ "$first" -gt "$iu" ] && first=$iu
    [ "${sc[0]}" = "$first" ] || amb="${amb:+$amb; }the refused first segment carries ${sc[0]} bytes, expected min(len, iounit)=$first: unusual segmentation, unknown how much was consumed"
  fi
  if [ -n "$amb" ]; then WIRE_WHY=$amb; return 2; fi
  return 0
}

# ---- per-case records ----------------------------------------------------------
# DIAG_DIR  where records go. Unset: recording is off by design.
# DIAG_REQUIRED=1  (phase wdiag) the directory must exist and be the same one
#   (DIAG_ID = "dev:inode" recorded when it was created) for every record; a
#   record that cannot be written, completed and read back is an error.
# oracle_record DESC N0 N1 "VERDICTS" PROBE_ARGS... : returns 1 and sets REC_WHY
#   when the record could not be written completely.
REC_WHY=""
# Expected-content memory (M002-M, L2): for every record that was completed, the
# name, the case and the sha256 of the COMPLETE file, taken when it was written and
# kept in this process. diag_verify_all compares the files against it at the end.
declare -A REC_NAME=() REC_HASH=() REC_CASE=()
oracle_records_reset() { DIAG_SEQ=0; REC_NAME=(); REC_HASH=(); REC_CASE=(); }
# indent2 TEXT : TEXT with two spaces before every line, through sed. The status of
# the filter is checked by the caller; the producer is a here-string (it cannot fail).
indent2() { sed 's/^/  /' <<<"$1"; }
# indent2_ref TEXT : the same, by a second, independent route (no external filter)
indent2_ref() { local l; while IFS= read -r l; do printf '  %s\n' "$l"; done <<<"$1"; }
# record_compose DESC N0 N1 VERDICTS ARGS... : sets REC_BODY (without the end marker).
# Every component is checked and the pieces that matter as evidence (the probe's DIAG
# lines and the raw server-log window) are compared with an independent derivation of
# the same text, so that a filter that failed, or silently dropped lines, is an error
# and not an empty section. Returns 1 and sets REC_WHY otherwise.
REC_BODY=""
record_compose() {
  local d=$1 n0=$2 n1=$3 v=$4 i=0 p w out="" win win2 ind ref nl
  shift 4
  out+="case:       $d"$'\n'
  out+="probe args: $(redact_args "$@")"$'\n'
  out+="probe rc:   ${REC_RC:-?}"$'\n'
  out+="probe out:  ${REC_OUT//$'\n'/ | }"$'\n'
  out+="probe diag: (one line per system call; ret = value returned, errno only if ret < 0)"$'\n'
  if [ -n "${REC_DIAG:-}" ]; then
    ind=$(indent2 "$REC_DIAG") || { REC_WHY="the filter that indents the DIAG lines failed"; return 1; }
    ref=$(indent2_ref "$REC_DIAG") || { REC_WHY="the reference formatter of the DIAG lines failed"; return 1; }
    [ "$ind" = "$ref" ] || { REC_WHY="the DIAG lines did not reach the record intact"; return 1; }
    out+="$ind"$'\n'
  else
    out+="  (none)"$'\n'
  fi
  out+="log window: lines $((n0 + 1))..$n1 of ${LOG:-<no log>} (complete, not shortened)"$'\n'
  if [ -n "${LOG:-}" ] && [ "$n1" -gt "$n0" ]; then
    [ -r "$LOG" ] || { REC_WHY="the server log cannot be read to record the window"; return 1; }
    win=$(sed -n "$((n0 + 1)),${n1}p" -- "$LOG") || { REC_WHY="reading the log window failed"; return 1; }
    win2=$(awk -v a="$n0" -v b="$n1" 'NR > a && NR <= b' "$LOG") || { REC_WHY="re-reading the log window failed"; return 1; }
    [ -n "$win" ] && [ "$win" = "$win2" ] || { REC_WHY="the log window is empty or differs between two readings"; return 1; }
    nl=$(wc -l <<<"$win") || { REC_WHY="counting the window lines failed"; return 1; }
    [ "${nl// /}" = "$((n1 - n0))" ] || { REC_WHY="the log window has ${nl// /} lines, $((n1 - n0)) expected"; return 1; }
    ind=$(indent2 "$win") || { REC_WHY="the filter that indents the log window failed"; return 1; }
    ref=$(indent2_ref "$win") || { REC_WHY="the reference formatter of the log window failed"; return 1; }
    [ "$ind" = "$ref" ] || { REC_WHY="the raw exchanges did not reach the record intact"; return 1; }
    out+="$ind"$'\n'
  fi
  [ -n "${REC_WIRE:-}" ] && out+="wire:       $REC_WIRE   (what the server built as replies; not proof of delivery to the process)"$'\n'
  for p in ${STATE_PATHS:-}; do
    eval "w=\${PRE_$i-<not taken>}"; out+="state before: $p: ${w:-<not taken>}"$'\n'
    eval "w=\${POST_$i-<not taken>}"; out+="state after:  $p: ${w:-<not taken>}"$'\n'
    i=$((i + 1))
  done
  [ -n "${REC_EVID:-}" ] && out+="evidence:   $REC_EVID"$'\n'
  out+="verdicts:   $v"$'\n'
  REC_BODY=$out
  return 0
}
DIAG_SEQ=0
oracle_record() {
  local d=$1 f tmp slug want got seq
  REC_WHY=""
  [ -n "${DIAG_DIR:-}" ] || return 0
  if [ ! -d "$DIAG_DIR" ] || [ -L "$DIAG_DIR" ]; then
    [ "${DIAG_REQUIRED:-0}" = 1 ] || return 0      # optional recording that is not there
    REC_WHY="the evidence directory $DIAG_DIR is gone or is not a directory"; return 1
  fi
  if [ -n "${DIAG_ID:-}" ] && [ "$(stat -c %d:%i -- "$DIAG_DIR" 2>/dev/null)" != "$DIAG_ID" ]; then
    REC_WHY="the evidence directory $DIAG_DIR is not the one that was created (identity changed)"; return 1
  fi
  DIAG_SEQ=$((DIAG_SEQ + 1)); seq=$DIAG_SEQ
  slug=$(printf '%s' "$d" | tr -c 'A-Za-z0-9' '_' | cut -c1-40)
  f=$(printf '%s/%03d-%s.txt' "$DIAG_DIR" "$seq" "$slug")
  tmp=$(printf '%s/.%03d.tmp' "$DIAG_DIR" "$seq")
  record_compose "$@" || return 1
  # the end marker is added only after a successful composition
  REC_BODY+="end-of-record"$'\n'
  if ! printf '%s' "$REC_BODY" 2>/dev/null > "$tmp"; then REC_WHY="writing $tmp failed"; rm -f -- "$tmp"; return 1; fi
  want=$(sha256sum <<<"${REC_BODY%$'\n'}") || { REC_WHY="hashing the composed record failed"; rm -f -- "$tmp"; return 1; }
  got=$(sha256sum -- "$tmp" 2>/dev/null) || { REC_WHY="hashing the written record failed"; rm -f -- "$tmp"; return 1; }
  want=${want%% *}; got=${got%% *}
  if [ -z "$got" ] || [ "$got" != "$want" ]; then REC_WHY="the record written to $tmp does not read back intact"; rm -f -- "$tmp"; return 1; fi
  if ! mv -f -- "$tmp" "$f" 2>/dev/null; then REC_WHY="completing the record $f failed"; rm -f -- "$tmp"; return 1; fi
  if [ "$(tail -n 1 -- "$f" 2>/dev/null)" != "end-of-record" ]; then REC_WHY="the completed record $f is not readable"; return 1; fi
  got=$(sha256sum -- "$f" 2>/dev/null) || { REC_WHY="hashing the completed record $f failed"; return 1; }
  got=${got%% *}
  [ "$got" = "$want" ] || { REC_WHY="the completed record $f is not the composed one"; return 1; }
  # remembered NOW, in this process: the final check compares the files with these
  REC_NAME[$seq]=$f; REC_HASH[$seq]=$got; REC_CASE[$seq]=$d
  return 0
}
# diag_verify_all N : the evidence directory holds exactly N complete records,
# numbered 001..N, in the directory that was created, nothing else, and every file
# is the one written (name, case and sha256 remembered when it was completed).
diag_verify_all() {
  local n=$1 i f c=0 e names h seen=""
  REC_WHY=""
  if [ -z "${DIAG_DIR:-}" ] || [ ! -d "$DIAG_DIR" ] || [ -L "$DIAG_DIR" ]; then REC_WHY="the evidence directory is gone"; return 1; fi
  if [ -n "${DIAG_ID:-}" ] && [ "$(stat -c %d:%i -- "$DIAG_DIR" 2>/dev/null)" != "$DIAG_ID" ]; then
    REC_WHY="the evidence directory is not the one that was created"; return 1; fi
  names=$(ls -A -- "$DIAG_DIR" 2>/dev/null) || { REC_WHY="cannot list the evidence directory"; return 1; }
  while IFS= read -r e; do
    [ -n "$e" ] || continue
    c=$((c + 1))
  done <<<"$names"
  if [ "$c" != "$n" ]; then REC_WHY="the evidence directory holds $c entries, $n records expected: $(printf '%s' "$names" | tr '\n' ' ')"; return 1; fi
  if [ "${#REC_NAME[@]}" != "$n" ]; then REC_WHY="${#REC_NAME[@]} records were completed in this run, $n expected"; return 1; fi
  for ((i = 1; i <= n; i++)); do
    f=${REC_NAME[$i]:-}
    [ -n "$f" ] || { REC_WHY="record $(printf '%03d' "$i") was never completed"; return 1; }
    [ "$(dirname -- "$f")" = "$DIAG_DIR" ] || { REC_WHY="record $f is outside the evidence directory"; return 1; }
    [ -f "$f" ] && [ ! -L "$f" ] || { REC_WHY="record $f is missing or is not a regular file"; return 1; }
    [ "$(tail -n 1 -- "$f" 2>/dev/null)" = "end-of-record" ] || { REC_WHY="record $f is incomplete (no end marker)"; return 1; }
    h=$(sha256sum -- "$f" 2>/dev/null) || { REC_WHY="cannot hash record $f"; return 1; }
    h=${h%% *}
    [ "$h" = "${REC_HASH[$i]:-x}" ] || { REC_WHY="record $f (case '${REC_CASE[$i]}') is not what was written: its sha256 differs from the one remembered when it was completed"; return 1; }
    grep -q '^case: ' "$f" && grep -q '^verdicts: ' "$f" && grep -q '^probe diag: ' "$f" || { REC_WHY="record $f lacks its case, diagnostic or verdict lines"; return 1; }
    grep -q '^evidence:   complete and consistent$' "$f" || { REC_WHY="record $f does not carry complete, consistent evidence"; return 1; }
    case "$seen" in *"|${REC_CASE[$i]}|"*) REC_WHY="two records carry the same case '${REC_CASE[$i]}': ten distinct cases are required"; return 1;; esac
    seen="$seen|${REC_CASE[$i]}|"
  done
  return 0
}

# Starts a case: every field of the previous one is gone.
oracle_case_reset() {
  local i=0 p
  ORACLE_WHY=""; REC_RC=""; REC_OUT=""; REC_DIAG=""; REC_EVID=""; REC_WIRE=""; REC_WHY=""
  EVID_WHY=""; WIRE_WHY=""; WIRE_NOTE=""; EVID_WRITE_RET=""; EVID_WANT=""
  R_STATUS=""; R_STAGE=""; R_ERRNO=""
  RUN_RC=0; RUN_OUT=""; RUN_DIAG=""
  for p in ${STATE_PATHS:-}; do
    eval "PRE_$i='<not taken>'; POST_$i='<not taken>'"
    i=$((i + 1))
  done
}

# Runs one precondition/postcondition command (CTL_*). 0 = holds. A check that
# could not READ (as opposed to one that read something different) sets CTL_STRUCT=1.
CTL_WHY=""; CTL_STRUCT=0
ctl_run() { # command and arguments
  [ $# -gt 0 ] || return 0
  CTL_WHY=""; CTL_STRUCT=0
  if ! "$@"; then ORACLE_WHY="${CTL_WHY:-$1 failed}"; return 1; fi
  return 0
}

# A case that could not be judged: it fails, and the body must stop.
oracle_inconclusive() { # DESC WHY
  EVIDENCE_BROKEN=1
  bad "$1" "INCONCLUSIVE: $2"
  oracle_abort "evidence is incomplete, ambiguous or inconsistent ($1: $2)"
}

# The checks before a probe, with the trust gate between every group of reads
# (the gap between them is the only thing the gate cannot close; it is kept as
# small as the operations allow). Uses the caller's local array "pre".
# 0 = ready. Otherwise ORACLE_WHY and PRESTAGE_KIND (trust | session | state).
PRESTAGE_KIND=""
oracle_prestage() {
  PRESTAGE_KIND=""
  if ! oracle_trust; then PRESTAGE_KIND=trust; ORACLE_WHY="trust in the mount was lost ($TRUST_WHY); nothing was done"; return 1; fi
  if [ -n "${ALIVE:-}" ] && ! $ALIVE; then PRESTAGE_KIND=session; ORACLE_WHY="the session is not functional before the probe"; return 1; fi
  if ! oracle_trust; then PRESTAGE_KIND=trust; ORACLE_WHY="trust in the mount was lost ($TRUST_WHY); nothing further was done"; return 1; fi
  if [ ${#pre[@]} -gt 0 ] && ! ctl_run "${pre[@]}"; then
    PRESTAGE_KIND=state; [ "$TRUST_LOST" = 1 ] && PRESTAGE_KIND=trust; return 1; fi
  if ! oracle_trust; then PRESTAGE_KIND=trust; ORACLE_WHY="trust in the mount was lost ($TRUST_WHY); nothing further was done"; return 1; fi
  if ! take_state PRE; then PRESTAGE_KIND=state; [ "$TRUST_LOST" = 1 ] && PRESTAGE_KIND=trust; return 1; fi
  # the interval between the checks above and the probe is as short as it can be
  if ! oracle_trust; then PRESTAGE_KIND=trust; ORACLE_WHY="trust in the mount was lost ($TRUST_WHY); the probe was not run"; return 1; fi
  return 0
}

# Shared body. $1 = expect|observe ; the rest is documented above.
oracle_run() {
  local mode=$1 d=$2 want_stage=$3 want_errno=$4 spec=$5 n0 n1 ev0 ev1 rc out i p v w wrc
  local cv=PASS cw="" pv=PASS pw="" sv=PASS sw="" client_ok=1 vt arc aout evid="n/a" is_wseq=0 struct_why=""
  local -a pre=() post=()
  shift 5
  pre=("${CTL_PRE[@]+"${CTL_PRE[@]}"}"); post=("${CTL_POST[@]+"${CTL_POST[@]}"}")
  CTL_PRE=(); CTL_POST=()
  [ "$1" = wseq ] && is_wseq=1
  oracle_case_reset
  ev0=$(log_events)
  # H1: nothing is done to the mount unless it is still exactly ours, checked
  # between every group of operations
  if ! oracle_prestage; then
    bad "$d" "precondition: $ORACLE_WHY"
    if [ "$PRESTAGE_KIND" = trust ]; then oracle_abort "trust in the mount was lost before '$d': ${TRUST_WHY:-$ORACLE_WHY}"
    elif [ "${ORACLE_STRICT:-0}" = 1 ]; then oracle_abort "structural precondition failure of '$d' ($PRESTAGE_KIND): $ORACLE_WHY"; fi
    return 1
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
    wire_check "$n0" "$n1" "$spec" "$woff" "$wl"; wrc=$?
    case $wrc in
      0) REC_WIRE=$WIRE_NOTE;;
      2) pv=INCONCLUSIVE; pw=$WIRE_WHY; REC_WIRE="${WIRE_NOTE:+$WIRE_NOTE; }AMBIGUOUS: $WIRE_WHY"
         if [ "$evid" != INCOMPLETE ]; then evid=INCOMPLETE; EVID_WHY="ambiguous wire evidence: $WIRE_WHY"; REC_EVID="INCOMPLETE: $EVID_WHY"; fi;;
      *) pv=FAIL; pw=$WIRE_WHY; REC_WIRE="${WIRE_NOTE:+$WIRE_NOTE; }NOT CORRELATED: $WIRE_WHY";;
    esac
  elif ! rerror_in_window "$n0" "$n1" "$spec"; then
    pv=FAIL; pw=$ORACLE_WHY
  fi

  # ---- state verdict: integrity, only when it is safe to touch the mount again
  if ! oracle_trust; then
    sv=SKIPPED; sw="not safe to touch the mount again ($TRUST_WHY); no further operation was made"
  else
    if [ -n "${ALIVE:-}" ] && ! $ALIVE; then
      sv=FAIL; struct_why="the session no longer works"
      if [ "$client_ok" = 1 ]; then sw="refused as wanted ($R_ERRNO) but the session no longer works"
      else sw="the session no longer works"; fi
    fi
    if ! oracle_trust; then sv=SKIPPED; sw="${sw:+$sw; }not safe to touch the mount again ($TRUST_WHY)"
    elif take_state POST; then
      i=0
      for p in ${STATE_PATHS:-}; do
        eval "v=\$PRE_$i; w=\$POST_$i"
        if [ "$v" != "$w" ]; then
          sv=FAIL; sw="${sw:+$sw; }state of $p changed by a refused operation: $v -> $w"
          struct_why="the state of $p changed unexpectedly: $v -> $w"
        fi
        i=$((i + 1))
      done
    elif [ "$TRUST_LOST" = 1 ]; then
      sv=SKIPPED; sw="${sw:+$sw; }not safe to touch the mount again ($TRUST_WHY)"
    else
      sv=FAIL; sw="${sw:+$sw; }after the refusal: $ORACLE_WHY"; struct_why="the state could not be sampled afterwards: $ORACLE_WHY"
    fi
    if [ "$sv" != SKIPPED ] && [ ${#post[@]} -gt 0 ]; then
      if ! oracle_trust; then sv=SKIPPED; sw="${sw:+$sw; }not safe to touch the mount again ($TRUST_WHY)"
      elif ! ctl_run "${post[@]}"; then
        if [ "$TRUST_LOST" = 1 ]; then sv=SKIPPED; sw="${sw:+$sw; }not safe to touch the mount again ($TRUST_WHY)"
        else sv=FAIL; sw="${sw:+$sw; }after the refusal: $ORACLE_WHY"
             if [ "$CTL_STRUCT" = 1 ]; then struct_why="the state could not be read afterwards: $ORACLE_WHY"
             else struct_why="the state is not what it was before the refused operation: $ORACLE_WHY"; fi; fi
      fi
    fi
    for p in ${ABSENT_PATHS:-}; do
      [ "$sv" = SKIPPED ] && break
      if ! oracle_trust; then sv=SKIPPED; sw="${sw:+$sw; }not safe to touch the mount again ($TRUST_WHY)"; break; fi
      run_probe "${BOUND:-15}" stat "$p"; arc=$RUN_RC; aout=$RUN_OUT
      if [ "$arc" != 1 ] || [ "$aout" != "RESULT v1 status=err stage=stat errno=ENOENT" ]; then
        sv=FAIL; sw="${sw:+$sw; }$p should not exist after the refusal (probe: rc=$arc $aout)"
        struct_why="$p exists after a refused creation"
      fi
    done
    # Judged LAST, after every read above: lines those reads wrote lie beyond
    # n1 and must not be mistaken for the probe's own evidence.
    ev1=$(log_events)
    if [ "$ev0" != "$ev1" ]; then
      sv=FAIL; sw="${sw:+$sw; }connection changed (admit/close in the server log) between the first and last check"
      struct_why="the connection changed"
    fi
  fi

  vt="client=$cv protocol=$pv state=$sv"
  [ "$evid" != "n/a" ] && vt="$vt evidence=$evid"
  if ! oracle_record "$d" "$n0" "$n1" "$vt" "$@"; then
    EVID_WHY="the record could not be completed: $REC_WHY"
    evid=INCOMPLETE; REC_EVID="INCOMPLETE: $EVID_WHY"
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
    # a divergence of the CLIENT or of the server's answer is a diagnostic result and the
    # run goes on; a failure of the session, of the state sampling or of the connection is
    # structural and ends the body
    if [ -n "$struct_why" ] && [ "${ORACLE_STRICT:-0}" = 1 ]; then oracle_abort "structural failure in '$d': $struct_why"; fi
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
#   protocol  the Twrite segments (see wire_check "accept"): same connection, one
#             open fid of this probe, contiguous offsets, rcount == count, total
#             == the bytes asked, every reply of the right type;
#   state     CTL_PRE held before, CTL_POST holds after (content/size/hash the
#             caller can compute independently), session alive, SAFE, same
#             connection.
#   evidence  the DIAG record is complete and coherent.
expect_write_ok() {
  local d=$1 n0 n1 ev0 ev1 rc out cv=PASS cw="" pv=PASS pw="" sv=PASS sw="" evid=OK woff wl vt wrc
  local -a pre=() post=()
  shift
  pre=("${CTL_PRE[@]+"${CTL_PRE[@]}"}"); post=("${CTL_POST[@]+"${CTL_POST[@]}"}")
  CTL_PRE=(); CTL_POST=()
  oracle_case_reset
  if [ "$1" != wseq ]; then bad "$d" "expect_write_ok needs a wseq probe"; return 1; fi
  ev0=$(log_events)
  if ! oracle_prestage; then
    bad "$d" "precondition: $ORACLE_WHY"
    if [ "$PRESTAGE_KIND" = trust ]; then oracle_abort "trust in the mount was lost before '$d': ${TRUST_WHY:-$ORACLE_WHY}"; fi
    return 1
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
  wire_check "$n0" "$n1" accept "$woff" "$wl"; wrc=$?
  case $wrc in
    0) REC_WIRE=$WIRE_NOTE;;
    2) pv=INCONCLUSIVE; pw=$WIRE_WHY; REC_WIRE="${WIRE_NOTE:+$WIRE_NOTE; }AMBIGUOUS: $WIRE_WHY"
       if [ "$evid" != INCOMPLETE ]; then evid=INCOMPLETE; EVID_WHY="ambiguous wire evidence: $WIRE_WHY"; REC_EVID="INCOMPLETE: $EVID_WHY"; fi;;
    *) pv=FAIL; pw=$WIRE_WHY; REC_WIRE="${WIRE_NOTE:+$WIRE_NOTE; }NOT CORRELATED: $WIRE_WHY";;
  esac
  # state
  if ! oracle_trust; then
    sv=SKIPPED; sw="not safe to touch the mount again ($TRUST_WHY); no further operation was made"
  else
    if [ -n "${ALIVE:-}" ] && ! $ALIVE; then sv=FAIL; sw="the session no longer works"; fi
    if ! oracle_trust; then sv=SKIPPED; sw="not safe to touch the mount again ($TRUST_WHY)"
    elif ! take_state POST; then
      if [ "$TRUST_LOST" = 1 ]; then sv=SKIPPED; sw="not safe to touch the mount again ($TRUST_WHY)"
      else sv=FAIL; sw="${sw:+$sw; }after the write: $ORACLE_WHY"; fi
    fi
    if [ "$sv" != SKIPPED ] && [ ${#post[@]} -gt 0 ]; then
      if ! oracle_trust; then sv=SKIPPED; sw="not safe to touch the mount again ($TRUST_WHY)"
      elif ! ctl_run "${post[@]}"; then
        if [ "$TRUST_LOST" = 1 ]; then sv=SKIPPED; sw="not safe to touch the mount again ($TRUST_WHY)"
        else sv=FAIL; sw="${sw:+$sw; }the write did not leave the expected data: $ORACLE_WHY"; fi
      fi
    fi
    ev1=$(log_events)
    if [ "$ev0" != "$ev1" ]; then sv=FAIL; sw="${sw:+$sw; }connection changed (admit/close in the server log)"; fi
  fi
  vt="client=$cv protocol=$pv state=$sv evidence=$evid"
  if ! oracle_record "$d" "$n0" "$n1" "$vt" "$@"; then
    EVID_WHY="the record could not be completed: $REC_WHY"
    evid=INCOMPLETE; REC_EVID="INCOMPLETE: $EVID_WHY"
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
