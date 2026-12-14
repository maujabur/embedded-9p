# SPDX-License-Identifier: MIT
# shellcheck shell=bash
#
# The three msize values of an experiment (audit M04), never conflated and
# never assumed. All come from evidence of THIS run:
#   client_requested_msize  what the mount asked for (mount option)
#   server_max_msize        the server's configured ceiling (its startup banner)
#   wire request/accepted   the Tversion/Rversion pair the server logged
#   negotiated_msize        the value the kernel reports in the live mount line
# msize_check fails on unknown, non-numeric or inconsistent values, and on a
# mismatch against EXPECT_NEGOTIATED when the caller asserts one.
#   msize_collect SERVER_LOG MOUNT_LINE REQUESTED
#   msize_check              -> 0 only if everything is known and consistent
msize_collect() {
  local log=$1 line=$2 req=$3 ver
  M_REQ=$req
  M_SRV=$(sed -n 's/.*server_max_msize=\([0-9][0-9]*\).*/\1/p' "$log" 2>/dev/null | tail -n 1)
  M_NEG=$(printf '%s\n' "$line" | sed -n 's/.*[ ,]msize=\([0-9][0-9]*\).*/\1/p' | head -n 1)
  ver=$(grep -o 'Tversion msize=[0-9]* -> Rversion msize=[0-9]*' "$log" 2>/dev/null | tail -n 1)
  M_WIRE_REQ=$(printf '%s\n' "$ver" | sed -n 's/Tversion msize=\([0-9]*\) .*/\1/p')
  M_WIRE_ACC=$(printf '%s\n' "$ver" | sed -n 's/.*Rversion msize=\([0-9]*\)/\1/p')
  M_DESC="client_requested_msize=${M_REQ:-unknown} server_max_msize=${M_SRV:-unknown} wire_tversion=${M_WIRE_REQ:-unknown} wire_rversion=${M_WIRE_ACC:-unknown} negotiated_msize=${M_NEG:-unknown}"
}
# shellcheck disable=SC2034  # MSIZE_WHY is read by the caller
msize_check() {
  local v min
  for v in "$M_REQ" "$M_SRV" "$M_WIRE_REQ" "$M_WIRE_ACC" "$M_NEG"; do
    case $v in ''|*[!0-9]*) MSIZE_WHY="an msize value is unknown or not a number: $M_DESC"; return 1;; esac
  done
  if [ "$M_WIRE_REQ" != "$M_REQ" ]; then
    MSIZE_WHY="the client requested $M_REQ but the wire shows $M_WIRE_REQ: $M_DESC"; return 1
  fi
  min=$M_REQ; [ "$M_SRV" -lt "$min" ] && min=$M_SRV
  if [ "$M_WIRE_ACC" != "$min" ] || [ "$M_NEG" != "$min" ]; then
    MSIZE_WHY="negotiation is not min(requested, server max)=$min: $M_DESC"; return 1
  fi
  if [ -n "${EXPECT_NEGOTIATED:-}" ] && [ "$M_NEG" != "$EXPECT_NEGOTIATED" ]; then
    MSIZE_WHY="expected negotiated msize $EXPECT_NEGOTIATED, got $M_NEG: $M_DESC"; return 1
  fi
  MSIZE_WHY=""
  return 0
}
