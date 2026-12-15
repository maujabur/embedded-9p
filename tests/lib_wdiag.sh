# SPDX-License-Identifier: MIT
# shellcheck shell=bash
# shellcheck disable=SC2034  # WD_WHY, CTL_WHY, SESSION_PEER, WIRE_IOUNIT are read by callers
#
# Phase "wdiag": configuration gates and verified preparation (M002-I, audit
# M002-H findings H3 and H4). Source it after lib_msize.sh and
# lib_errno_oracle.sh. Nothing here touches a mount unless a function says so,
# and every operation on one is bounded in time and its result is checked.
#
# The historical parameters of M002-F A (SHA 65fa7619...) are FIXED, not
# defaults the operator may drift from:
#   mount option msize=8192, negotiated msize 4096 (EXPECT_NEGOTIATED), server
#   limited to --msize 4096, one active connection and one waiting.
# A different value stops the run before any write: a 4072-byte write only
# reaches the iounit limit (4096 - 24) when 4096 is what was negotiated.

WD_MSIZE=8192
WD_NEGOTIATED=4096
WD_SERVER_ARGS_REQUIRED="--msize 4096 --conns 1 --waiting 1"
WD_IOUNIT=$((WD_NEGOTIATED - 24))

# wdiag_static_check MSIZE EXPECT_NEGOTIATED EXTRA SERVER_ARGS
# Before anything is created or mounted. rc 0 = exactly the historical setup.
wdiag_static_check() {
  local msize=$1 neg=$2 extra=$3 args=$4 want got
  WD_WHY=""
  if [ "$msize" != "$WD_MSIZE" ]; then WD_WHY="MSIZE is '$msize', the historical run used $WD_MSIZE"; return 1; fi
  if [ "$neg" != "$WD_NEGOTIATED" ]; then WD_WHY="EXPECT_NEGOTIATED is '$neg', the historical run negotiated $WD_NEGOTIATED"; return 1; fi
  if [ -n "$extra" ]; then WD_WHY="extra mount options '$extra' change the experiment (-o is not allowed in phase wdiag)"; return 1; fi
  # exactly the three options, any order, no other word (a tail such as
  # '--conns 4' must not slip in as a duplicate)
  got=$(printf '%s\n' $args | paste -d' ' - - 2>/dev/null | sort | tr '\n' ',')
  want=$(printf '%s\n' $WD_SERVER_ARGS_REQUIRED | paste -d' ' - - | sort | tr '\n' ',')
  if [ "$got" != "$want" ] || [ "$(printf '%s\n' $args | wc -l)" != 6 ]; then
    WD_WHY="SERVER_ARGS is '$args', the historical run used '$WD_SERVER_ARGS_REQUIRED'"; return 1
  fi
  return 0
}

# wdiag_wire_gate SERVER_LOG
# After msize_collect on THIS run's evidence. rc 0 only if everything shown by
# the server and the kernel is the historical setup. Sets SESSION_PEER (the
# connection that negotiated) and WIRE_IOUNIT for the oracle.
wdiag_wire_gate() {
  local log=$1 banner
  WD_WHY=""
  if ! msize_check; then WD_WHY="msize: $MSIZE_WHY"; return 1; fi
  if [ "$M_REQ" != "$WD_MSIZE" ] || [ "$M_SRV" != "$WD_NEGOTIATED" ] || [ "$M_WIRE_REQ" != "$WD_MSIZE" ] ||
     [ "$M_WIRE_ACC" != "$WD_NEGOTIATED" ] || [ "$M_NEG" != "$WD_NEGOTIATED" ]; then
    WD_WHY="msize is not the historical 8192 -> 4096: $M_DESC"; return 1
  fi
  banner=$(grep -m1 'listening on' "$log" 2>/dev/null)
  case $banner in
    *" conns=1 waiting=1 "*) ;;
    *) WD_WHY="the server banner does not show conns=1 waiting=1: ${banner:-<none>}"; return 1;;
  esac
  SESSION_PEER=$(sed -n 's/^\[[0-9.]*\] *\([^ ]*\) Tversion msize=.*/\1/p' "$log" 2>/dev/null | tail -n 1)
  [ -n "$SESSION_PEER" ] || { WD_WHY="no Tversion line in the server log: the connection of the mount is unknown"; return 1; }
  WIRE_IOUNIT=$WD_IOUNIT
  return 0
}

# ---- bounded, verified operations (H3: preparation is part of the evidence) ----
# CTL_WHY carries the reason out of a failed check; CTL_STRUCT=1 says the check
# could not READ (infrastructure), as opposed to having read something different.
# The trust gate (oracle_trust, i.e. SAFE) is consulted between independent
# operations of a preparation or of a read, not only between cases: the gap
# between the query and the use cannot be closed, only made small, and it needs
# an exclusive bench.
wd_trust() {
  oracle_trust && return 0
  CTL_WHY="trust in the mount was lost ($TRUST_WHY)"; CTL_STRUCT=1
  return 1
}
chk_content() { # PATH EXPECTED (compared after $(...) strips trailing newlines)
  local got
  wd_trust || return 1
  got=$(timeout -k 2 15 cat -- "$1" 2>/dev/null) || { CTL_WHY="cannot read $1"; CTL_STRUCT=1; return 1; }
  [ "$got" = "$2" ] || { CTL_WHY="$1 holds '$got', expected '$2'"; return 1; }
}
chk_file() { # PATH SIZE SHA256
  local sz sum
  wd_trust || return 1
  sz=$(timeout -k 2 15 stat -c %s -- "$1" 2>/dev/null) || { CTL_WHY="cannot stat $1"; CTL_STRUCT=1; return 1; }
  wd_trust || return 1
  sum=$(timeout -k 2 30 sha256sum -- "$1" 2>/dev/null) || { CTL_WHY="cannot hash $1"; CTL_STRUCT=1; return 1; }
  sum=${sum%% *}
  if [ "$sz" != "$2" ] || [ "$sum" != "$3" ]; then
    CTL_WHY="$1 has size=$sz sha=${sum:0:12}, expected size=$2 sha=${3:0:12}"; return 1
  fi
}
# sha256 of a reference file with bytes [OFF, OFF+LEN) replaced by LEN copies of CHAR
overlay_sha() { # REF OFF LEN CHAR
  local ref=$1 off=$2 len=$3 ch=$4 sz
  sz=$(stat -c %s -- "$ref") || return 1
  { head -c "$off" "$ref"
    head -c "$len" /dev/zero | tr '\0' "$ch"
    tail -c "+$((off + len + 1))" "$ref"; } | sha256sum | cut -d' ' -f1
  [ "${PIPESTATUS[0]}" = 0 ] && [ "$sz" -ge $((off + len)) ]
}
# pick_fill REF OFF LEN EXCLUDE : a letter that (a) is not in EXCLUDE (the fills of the
# other controls) and (b) really changes the reference there, so that a write that
# changed nothing cannot look like one that did. Prints the letter; fails if none.
pick_fill() {
  local ref=$1 off=$2 len=$3 excl=$4 c refsha sha
  refsha=$(sha256sum -- "$ref" | cut -d' ' -f1) || return 1
  for c in A B C D E F G H I J K L M N O P Q R S T U V W X Y Z; do
    case $excl in *"$c"*) continue;; esac
    sha=$(overlay_sha "$ref" "$off" "$len" "$c") || return 1
    [ "$sha" != "$refsha" ] && { printf '%s' "$c"; return 0; }
  done
  return 1
}
# wd_put FILE SRC : write SRC into FILE through the mount, bounded
wd_put() {
  timeout -k 2 30 bash -c 'cat -- "$1" > "$2"' _ "$2" "$1" 2>/dev/null
}
# Establish and VERIFY the LED at 0 and the scratch at the reference content. Each
# step is preceded by the trust gate; rc 0 only if the post-condition was read back.
wd_prep_led0() { # MNT
  wd_trust || return 1
  timeout -k 2 30 bash -c 'echo 0 > "$1"' _ "$1/gpio/led" 2>/dev/null || { CTL_WHY="cannot set the LED to 0"; CTL_STRUCT=1; return 1; }
  chk_content "$1/gpio/led" 0
}
wd_prep_scratch() { # MNT REF SIZE SHA
  wd_trust || return 1
  wd_put "$1/scratch" "$2" || { CTL_WHY="cannot write the reference content into scratch"; CTL_STRUCT=1; return 1; }
  chk_file "$1/scratch" "$3" "$4"
}
