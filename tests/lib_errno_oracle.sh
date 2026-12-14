# SPDX-License-Identifier: MIT
# shellcheck shell=bash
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
  RUN_OUT=""
  if [ -n "${PROBE_PREFIX:-}" ]; then
    if [ -z "${PROBE_GUARD:-}" ] || ! declare -F "$PROBE_GUARD" >/dev/null; then
      RUN_RC=126; RUN_OUT="refused: a privileged probe needs a PROBE_GUARD function"; return
    fi
    if ! "$PROBE_GUARD" "$@"; then
      RUN_RC=126; RUN_OUT="refused by the probe guard: ${GUARD_WHY:-no reason given}"; return
    fi
  fi
  f=$(mktemp "${TMPDIR:-/tmp}/probe.XXXXXX") || { RUN_RC=125; return; }
  # shellcheck disable=SC2086  # PROBE_PREFIX is a command (e.g. "sudo"), possibly empty
  timeout -k 2 "$secs" ${PROBE_PREFIX:-} "$PROBE" "$@" > "$f" 2>&1 < /dev/null
  RUN_RC=$?
  RUN_OUT=$(cat "$f")
  rm -f "$f"
}
RUN_RC=0; RUN_OUT=""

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

# Shared body. $1 = expect|observe ; the rest is documented above.
oracle_run() {
  local mode=$1 d=$2 want_stage=$3 want_errno=$4 spec=$5 n0 n1 ev0 ev1 rc out i p v w
  shift 5
  ORACLE_WHY=""
  ev0=$(log_events)
  if [ -n "${ALIVE:-}" ] && ! $ALIVE; then
    bad "$d" "precondition: the session is not functional before the probe"; return 1
  fi
  take_state PRE || { bad "$d" "precondition: $ORACLE_WHY"; return 1; }
  n0=$(log_count)
  run_probe "${PROBE_TIMEOUT:-30}" "$@"; out=$RUN_OUT; rc=$RUN_RC
  n1=$(log_count)
  parse_probe "$out" "$rc" || { bad "$d" "$ORACLE_WHY"; return 1; }
  if [ "$R_STAGE" != "$want_stage" ]; then
    bad "$d" "failed at stage '$R_STAGE', wanted '$want_stage' ($out)"; return 1
  fi
  if is_disconnect_errno "$R_ERRNO" && [ "$R_ERRNO" != "$want_errno" ]; then
    bad "$d" "transport failure $R_ERRNO at stage $R_STAGE"; return 1
  fi
  if is_local_errno "$R_ERRNO" && [ "$R_ERRNO" != "$want_errno" ]; then
    bad "$d" "local/resource failure $R_ERRNO at stage $R_STAGE: not an answer of the server"; return 1
  fi
  if [ "$mode" = expect ]; then
    if [ "$R_ERRNO" != "$want_errno" ]; then
      bad "$d" "got $R_ERRNO, want $want_errno ($out)"; return 1
    fi
  fi
  if [ -n "${ALIVE:-}" ] && ! $ALIVE; then
    bad "$d" "refused as wanted ($R_ERRNO) but the session no longer works"; return 1
  fi
  take_state POST || { bad "$d" "after the refusal: $ORACLE_WHY"; return 1; }
  i=0
  for p in ${STATE_PATHS:-}; do
    eval "v=\$PRE_$i; w=\$POST_$i"
    if [ "$v" != "$w" ]; then
      bad "$d" "state of $p changed by a refused operation: $v -> $w"; return 1
    fi
    i=$((i + 1))
  done
  for p in ${ABSENT_PATHS:-}; do
    run_probe "${BOUND:-15}" stat "$p"; out=$RUN_OUT; rc=$RUN_RC
    if [ "$rc" != 1 ] || [ "$out" != "RESULT v1 status=err stage=stat errno=ENOENT" ]; then
      bad "$d" "$p should not exist after the refusal (probe: rc=$rc $out)"; return 1
    fi
  done
  # Judged LAST, after every read above: lines those reads wrote lie beyond
  # n1 and must not be mistaken for the probe's own evidence.
  rerror_in_window "$n0" "$n1" "$spec" || { bad "$d" "$ORACLE_WHY"; return 1; }
  ev1=$(log_events)
  if [ "$ev0" != "$ev1" ]; then
    bad "$d" "connection changed (admit/close in the server log) between the first and last check"; return 1
  fi
  if [ "$mode" = expect ]; then
    ok "$d  (stage=$R_STAGE errno=$R_ERRNO${spec:+, server: $spec})"
  else
    ok "$d  (OBSERVED, not judged: stage=$R_STAGE errno=$R_ERRNO${spec:+; server: $spec})"
  fi
}

expect_errno()  { local d=$1 st=$2 en=$3 sp=$4; shift 4; oracle_run expect  "$d" "$st" "$en" "$sp" "$@"; }
observe_errno() { local d=$1 st=$2 sp=$3; shift 3;         oracle_run observe "$d" "$st" ""    "$sp" "$@"; }
