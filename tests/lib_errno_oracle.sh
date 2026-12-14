# SPDX-License-Identifier: MIT
# shellcheck shell=bash
#
# Oracle for negative tests (audit C10). Source this file; it needs the
# caller to define say(), ok() and bad() and, optionally:
#   PROBE          path to the errno_probe binary (required)
#   PROBE_PREFIX   e.g. "sudo" to run the probe as root
#   PROBE_TIMEOUT  seconds (default 30)
#   LOG            server log (started with -v) for Rerror/admit evidence
#   ALIVE          name of a function that returns 0 while the mount works
#   STATE_CMD      a command line printing the state that must not change
#
# expect_errno DESC WANT_ERRNO WANT_RERROR PROBE_ARG...
#   Passes only if ALL hold:
#     1. the probe finished (no timeout, no crash, no usage error);
#     2. it reported an errno equal to WANT_ERRNO. Transport or local
#        failures (ECONNRESET, ENOTCONN, ESTALE, ETIMEDOUT, ...) never pass
#        unless the test asked for exactly that errno;
#     3. when LOG and WANT_RERROR (not "-") are given, the server logged an
#        Rerror with exactly that text during the call: the refusal came from
#        the SERVER, not from the kernel or a dead connection. ("-" skips this
#        check where the kernel may legitimately refuse first.);
#     4. the server saw no new admit/close (same connection, no reconnect);
#     5. ALIVE (if set) still passes: the session survived;
#     6. STATE_CMD (if set) printed the same text before and after.
log_count()  { [ -n "${LOG:-}" ] && [ -r "$LOG" ] && wc -l < "$LOG" || echo 0; }
log_events() { [ -n "${LOG:-}" ] && [ -r "$LOG" ] &&
               grep -cE '^\[[0-9.]+\] (admit|close) ' "$LOG" || echo 0; }

expect_errno() {
  local d=$1 want=$2 text=$3 n0 ev0 st0 st1 out rc line errno
  shift 3
  n0=$(log_count); ev0=$(log_events)
  [ -n "${STATE_CMD:-}" ] && st0=$(eval "$STATE_CMD" 2>&1)
  out=$(timeout "${PROBE_TIMEOUT:-30}" ${PROBE_PREFIX:-} "$PROBE" "$@" 2>&1); rc=$?
  case $rc in
    124|137) bad "$d" "TIMEOUT: a timeout is not a refusal"; return 1;;
  esac
  line=$(printf '%s\n' "$out" | grep '^RESULT ' | tail -n 1)
  if [ -z "$line" ]; then
    bad "$d" "no RESULT line (rc=$rc): local failure, not a refusal: ${out//$'\n'/ | }"; return 1
  fi
  case $line in
    "RESULT ok"*) bad "$d" "unexpectedly succeeded"; return 1;;
  esac
  errno=$(printf '%s\n' "$line" | sed -n 's/.*errno=\([A-Z0-9]*\).*/\1/p')
  case $errno in
    ECONNRESET|ENOTCONN|EPIPE|ESTALE|ETIMEDOUT|EHOSTUNREACH|ENETDOWN|ENETUNREACH|ECONNABORTED|ECONNREFUSED|ESHUTDOWN)
      if [ "$errno" != "$want" ]; then
        bad "$d" "transport failure $errno (wanted $want)"; return 1
      fi;;
  esac
  if [ "$errno" != "$want" ]; then
    bad "$d" "got $errno, want $want ($line)"; return 1
  fi
  if [ "$text" != "-" ] && [ -n "${LOG:-}" ]; then
    if ! tail -n +"$((n0 + 1))" "$LOG" | grep -qF "Rerror \"$text\""; then
      bad "$d" "$errno as wanted, but the server logged no Rerror \"$text\" for this call"
      return 1
    fi
  fi
  if [ -n "${LOG:-}" ] && [ "$(log_events)" != "$ev0" ]; then
    bad "$d" "connection changed during the call (admit/close in the server log)"; return 1
  fi
  if [ -n "${ALIVE:-}" ] && ! $ALIVE; then
    bad "$d" "refused as wanted ($errno) but the session is no longer functional"; return 1
  fi
  if [ -n "${STATE_CMD:-}" ]; then
    st1=$(eval "$STATE_CMD" 2>&1)
    if [ "$st0" != "$st1" ]; then
      bad "$d" "state changed by a refused operation: '$st0' -> '$st1'"; return 1
    fi
  fi
  ok "$d  (errno=$errno${text:+, server: $text})"
}

# observe_errno DESC WANT_RERROR PROBE_ARG...
#   For operations whose Linux errno is not known in advance (the kernel maps
#   the server's text through its own table). Records the REAL errno as an
#   INFO line, and still requires: the probe finished, a RESULT line exists,
#   the server logged Rerror WANT_RERROR for the call (when not "-"), the
#   connection did not change and ALIVE still passes. Does not judge the errno.
observe_errno() {
  local d=$1 text=$2 n0 ev0 out rc line st0 st1
  shift 2
  n0=$(log_count); ev0=$(log_events)
  [ -n "${STATE_CMD:-}" ] && st0=$(eval "$STATE_CMD" 2>&1)
  out=$(timeout "${PROBE_TIMEOUT:-30}" ${PROBE_PREFIX:-} "$PROBE" "$@" 2>&1); rc=$?
  case $rc in 124|137) bad "$d" "TIMEOUT"; return 1;; esac
  line=$(printf '%s\n' "$out" | grep '^RESULT ' | tail -n 1)
  [ -n "$line" ] || { bad "$d" "no RESULT line (rc=$rc): ${out//$'\n'/ | }"; return 1; }
  if [ "$text" != "-" ] && [ -n "${LOG:-}" ] &&
     ! tail -n +"$((n0 + 1))" "$LOG" | grep -qF "Rerror \"$text\""; then
    bad "$d" "observed '$line' but the server logged no Rerror \"$text\""; return 1
  fi
  if [ -n "${LOG:-}" ] && [ "$(log_events)" != "$ev0" ]; then
    bad "$d" "connection changed during the call"; return 1
  fi
  if [ -n "${ALIVE:-}" ] && ! $ALIVE; then
    bad "$d" "session no longer functional after: $line"; return 1
  fi
  if [ -n "${STATE_CMD:-}" ]; then
    st1=$(eval "$STATE_CMD" 2>&1)
    if [ "$st0" != "$st1" ]; then
      bad "$d" "state changed by a refused operation: '$st0' -> '$st1'"; return 1
    fi
  fi
  ok "$d  (OBSERVED, not judged: ${line#RESULT }${text:+; server: $text})"
}
