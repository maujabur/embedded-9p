# SPDX-License-Identifier: MIT
# shellcheck shell=bash
#
# Ownership discipline for privileged test scripts (M002-R R1, M002-D).
#
# Rule: a script may unmount, signal or delete ONLY what it acquired itself and
# can still prove is the same object. Nothing is registered before the
# acquisition succeeded, so a script that exits early cleans up NOTHING that
# existed before it. Uncertainty is never resolved by acting: an unreadable
# mountinfo, a replaced or stacked mount, or a mount below ours stops the
# operation, keeps the registry entry and is reported as a RESIDUE.
#
# Stub mode. SUDO and MOUNTINFO exist only so that unprivileged tests can
# replace them. They are honoured ONLY when E9P_TEST_STUBS=1; otherwise any
# other value aborts the script and the real "sudo" and /proc/self/mountinfo
# are used. A stub run announces itself in the output.
if [ "${E9P_TEST_STUBS:-0}" = 1 ]; then
  SUDO=${SUDO:-sudo}
  MOUNTINFO=${MOUNTINFO:-/proc/self/mountinfo}
  # shellcheck disable=SC2034  # read by the scripts that source this file
  STUB_MODE=1
else
  if { [ -n "${SUDO:-}" ] && [ "$SUDO" != sudo ]; } ||
     { [ -n "${MOUNTINFO:-}" ] && [ "$MOUNTINFO" != /proc/self/mountinfo ]; } ||
     [ -n "${PROBE_PREFIX:-}" ] || [ -n "${PROBE_GUARD:-}" ]; then
    echo "ABORT: SUDO, MOUNTINFO, PROBE_PREFIX and PROBE_GUARD are test hooks; they are refused unless E9P_TEST_STUBS=1 (never set it for a real run)." >&2
    exit 2
  fi
  SUDO=sudo
  MOUNTINFO=/proc/self/mountinfo
  # shellcheck disable=SC2034
  STUB_MODE=0
fi
declare -A OWNED_MNT=()
OWNED_ORDER=()
OWNED_DIRS=()
TRACKED=()

# monotonic milliseconds (CLOCK_BOOTTIME via /proc/uptime, 10 ms resolution)
mono_ms() { awk '{ printf "%d", $1 * 1000 }' /proc/uptime; }

# ---- mountinfo queries: success-and-empty is NOT the same as failure --------
mi_readable() { [ -r "$MOUNTINFO" ] && [ -f "$MOUNTINFO" ] || [ "$MOUNTINFO" = /proc/self/mountinfo ]; }
mi_entries() { # MNT -> "id majmin fstype" per entry exactly at MNT; rc 2 = cannot read
  mi_readable || return 2
  awk -v m="$1" '{
    fs=""; for (i = 1; i <= NF; i++) if ($i == "-") { fs = $(i + 1); break }
    mp = $5; gsub(/\\040/, " ", mp)
    if (mp == m) print $1, $3, fs }' "$MOUNTINFO" || return 2
}
mi_count() { local e; e=$(mi_entries "$1") || return 2; if [ -z "$e" ]; then echo 0; else printf '%s\n' "$e" | wc -l; fi; }
mi_identity() { # exactly one entry -> "id:majmin:fs"; rc 1 otherwise, 2 unreadable
  local e
  e=$(mi_entries "$1") || return 2
  [ -n "$e" ] && [ "$(printf '%s\n' "$e" | wc -l)" = 1 ] || return 1
  # shellcheck disable=SC2086
  set -- $e
  printf '%s:%s:%s' "$1" "$2" "$3"
}
# rc 0 = some mount is at or below MNT, 1 = none, 2 = mountinfo unreadable
mount_busy() {
  mi_readable || return 2
  awk -v m="$1" 'BEGIN { f = 0 } { mp = $5; gsub(/\\040/, " ", mp)
    if (mp == m || index(mp, m "/") == 1) f = 1 } END { exit f ? 0 : 1 }' "$MOUNTINFO"
  case $? in 0) return 0;; 1) return 1;; *) return 2;; esac
}
# rc 0 = a mount strictly BELOW MNT exists, 1 = none, 2 = unreadable
mount_descendants() {
  mi_readable || return 2
  awk -v m="$1" 'BEGIN { f = 0 } { mp = $5; gsub(/\\040/, " ", mp)
    if (index(mp, m "/") == 1) f = 1 } END { exit f ? 0 : 1 }' "$MOUNTINFO"
  case $? in 0) return 0;; 1) return 1;; *) return 2;; esac
}

# The super-block options of the mount at MNT (what /proc/mounts shows in its
# fourth column), read from mountinfo so that stub runs and real runs agree.
mnt_options() {
  mi_readable || return 2
  awk -v m="$1" '{ mp = $5; gsub(/\\040/, " ", mp)
    if (mp != m) next
    for (i = 1; i <= NF; i++) if ($i == "-") { print $(i + 3); exit } }' "$MOUNTINFO"
}

# ---- mounts ---------------------------------------------------------------
acquire_mount() {
  local mnt=$1 id n rc
  shift
  mount_busy "$mnt"; rc=$?
  case $rc in
    0) say "ABORT: $mnt is already a mount point (or has mounts below it). Not ours: nothing will be mounted, unmounted or modified."; return 2;;
    2) say "ABORT: cannot read $MOUNTINFO: not assuming $mnt is free. Nothing was mounted."; return 2;;
  esac
  "$@" || { say "mount command failed; nothing was acquired"; return 1; }
  n=$(mi_count "$mnt") || { say "ABORT: cannot read $MOUNTINFO after mounting $mnt. Ownership unknown: NOT registering, NOT unmounting. Inspect by hand."; return 2; }
  if [ "$n" != 1 ]; then
    say "ABORT: expected exactly one mount at $mnt after mounting, found $n. Ownership is ambiguous: NOT unmounting anything. Inspect by hand."
    return 2
  fi
  id=$(mi_identity "$mnt") || { say "ABORT: cannot establish the identity of the new mount at $mnt."; return 2; }
  case $id in
    *:9p) ;;
    *) say "ABORT: the new mount at $mnt is not 9p ($id). Not registering it."; return 2;;
  esac
  OWNED_MNT[$mnt]=$id
  OWNED_ORDER+=("$mnt")
  say "INFO  acquired mount $mnt (identity $id)"
}

_forget() {
  local mnt=$1 keep=() m
  unset "OWNED_MNT[$mnt]"
  for m in "${OWNED_ORDER[@]:-}"; do [ -n "$m" ] && [ "$m" != "$mnt" ] && keep+=("$m"); done
  OWNED_ORDER=("${keep[@]:-}")
  [ "${OWNED_ORDER[0]:-}" = "" ] && OWNED_ORDER=()
}

# True only if MNT is registered AND mountinfo is readable AND shows exactly the
# registered identity. Sets PRE_WHY when false.
_owned_still() {
  local mnt=$1 now rc
  PRE_WHY=""
  [ -n "${OWNED_MNT[$mnt]:-}" ] || { PRE_WHY="$mnt was never acquired by this run"; return 1; }
  now=$(mi_identity "$mnt"); rc=$?
  case $rc in
    2) PRE_WHY="mountinfo is unreadable"; return 1;;
    1) PRE_WHY="no single mount at $mnt (gone, or stacked)"; return 1;;
  esac
  [ "$now" = "${OWNED_MNT[$mnt]}" ] || { PRE_WHY="the mount at $mnt is no longer ours (was ${OWNED_MNT[$mnt]}, now $now)"; return 1; }
  return 0
}
# Everything that must hold before ANY umount (normal, forced or lazy):
# readable mountinfo, our exact identity, no mount below it.
# rc 0 = go, 3 = refuse (reason in PRE_WHY), 4 = already gone (nothing to do)
_umount_preflight() {
  local mnt=$1 n rc
  n=$(mi_count "$mnt"); rc=$?
  if [ "$rc" = 2 ]; then PRE_WHY="mountinfo is unreadable"; return 3; fi
  if [ "$n" = 0 ]; then
    mount_descendants "$mnt"; rc=$?
    if [ "$rc" = 0 ]; then PRE_WHY="$mnt has mounts below it but is not itself mounted"; return 3; fi
    return 4
  fi
  _owned_still "$mnt" || return 3
  mount_descendants "$mnt"; rc=$?
  case $rc in
    0) PRE_WHY="mounts exist below $mnt that are not ours"; return 3;;
    2) PRE_WHY="mountinfo is unreadable"; return 3;;
  esac
  return 0
}

# 0 released, 1 umount failed (still ours), 3 refused: NOTHING was touched
release_mount() {
  local mnt=$1 rc n
  [ -n "${OWNED_MNT[$mnt]:-}" ] || return 0              # never ours
  _umount_preflight "$mnt"; rc=$?
  case $rc in
    4) _forget "$mnt"; return 0;;
    3) say "ABORT: not unmounting $mnt: $PRE_WHY"; return 3;;
  esac
  timeout -k 2 20 $SUDO umount "$mnt" >/dev/null 2>&1
  n=$(mi_count "$mnt") || { say "ABORT: cannot confirm the outcome of umount $mnt (mountinfo unreadable); keeping it registered"; return 3; }
  if [ "$n" = 0 ]; then _forget "$mnt"; return 0; fi
  say "WARN  umount $mnt did not remove the mount"
  return 1
}

# Lazy/forced detach of OUR mount: same preflight, never the first attempt
force_release_mount() {
  local mnt=$1 rc n
  _umount_preflight "$mnt"; rc=$?
  case $rc in
    4) _forget "$mnt"; return 0;;
    3) say "ABORT: not forcing $mnt: $PRE_WHY"; return 3;;
  esac
  say "WARN  recovery: lazy/forced umount of OUR mount $mnt (identity ${OWNED_MNT[$mnt]})"
  timeout -k 2 20 $SUDO umount -f -l "$mnt" >/dev/null 2>&1
  n=$(mi_count "$mnt") || { say "ABORT: cannot confirm the outcome of the forced umount of $mnt; keeping it registered"; return 3; }
  if [ "$n" = 0 ]; then _forget "$mnt"; return 0; fi
  return 1
}

# Returns the number of registered mounts still present (0 = clean).
cleanup_mounts() {
  local i mnt rc
  for ((i = ${#OWNED_ORDER[@]} - 1; i >= 0; i--)); do
    mnt=${OWNED_ORDER[$i]:-}
    [ -n "$mnt" ] || continue
    release_mount "$mnt"; rc=$?
    if [ "$rc" = 1 ]; then force_release_mount "$mnt"; fi
  done
  mounts_left
}
mounts_left() { local n=0 m; for m in "${OWNED_ORDER[@]:-}"; do [ -n "$m" ] && n=$((n + 1)); done
                [ "$n" -eq 0 ] || say "RESIDUE: $n mount(s) of this run are still present: ${OWNED_ORDER[*]}"
                return "$n"; }

# ---- directories we created ------------------------------------------------
# acquire_dir DIR : creates it with $SUDO mkdir if absent; records ownership
# only when it was really created by us and now exists.
acquire_dir() {
  local d=$1
  [ -d "$d" ] && return 0
  $SUDO mkdir "$d" || { say "ABORT: cannot create $d"; return 1; }
  [ -d "$d" ] || { say "ABORT: mkdir reported success but $d does not exist"; return 1; }
  OWNED_DIRS+=("$d")
}
# Removes only directories we created, only if no mount is at or below them.
release_dirs() {
  local d rc bad=0
  for d in "${OWNED_DIRS[@]:-}"; do
    [ -n "$d" ] || continue
    mount_busy "$d"; rc=$?
    if [ "$rc" != 1 ]; then say "RESIDUE: not removing $d (mount present or mountinfo unreadable)"; bad=$((bad + 1)); continue; fi
    $SUDO rmdir "$d" 2>/dev/null
    if [ -d "$d" ]; then say "RESIDUE: $d could not be removed"; bad=$((bad + 1)); fi
  done
  OWNED_DIRS=()
  return "$bad"
}

# ---- processes: only by recorded identity, always bounded -------------------
proc_start() { awk '{print $22}' "/proc/$1/stat" 2>/dev/null; }
# child_register VAR PID : remember pid + start time (pid reuse protection)
child_register() { local st; st=$(proc_start "$2") || return 1
                   [ -n "$st" ] || return 1
                   printf -v "$1" '%s:%s' "$2" "$st"; }
child_alive() { local pid=${1%%:*} st=${1#*:}; [ -n "$pid" ] && [ "$(proc_start "$pid")" = "$st" ]; }
# track_child PID : register in the cleanup list (the PID must be a process this
# shell started with &). Sets LAST_REF. A failed registration is an error.
track_child() {
  local ref
  child_register ref "$1" || { say "WARN  could not record the identity of child $1 (already gone?)"; LAST_REF=""; return 1; }
  TRACKED+=("$ref")
  # shellcheck disable=SC2034  # read by the caller
  LAST_REF=$ref
}
# descendant_refs PID : "pid:start" of every process below PID (by parent
# links, never by name), parents before children
descendant_refs() {
  local root=$1 pid st
  ps -e -o pid=,ppid= 2>/dev/null | awk -v r="$root" '
    { par[$1] = $2; pids[NR] = $1 }
    END { n = 0; for (round = 0; round < 8; round++) for (i in pids) { p = pids[i]
            if (!(p in seen) && (par[p] == r || (par[p] in seen))) { seen[p] = 1; print p } } }' |
  while read -r pid; do
    st=$(proc_start "$pid") && [ -n "$st" ] && echo "$pid:$st"
  done
}
# reap_child REF SECS : CONT, TERM, bounded wait, KILL, bounded wait; the
# descendants present at the start are reaped the same way (by identity).
# rc 0 = all gone, 1 = something still alive (RESIDUE reported). Never blocks.
reap_child() {
  local ref=$1 secs=${2:-3} pid i d desc rc=0
  [ -n "$ref" ] || return 0
  pid=${ref%%:*}
  desc=$(descendant_refs "$pid")
  if child_alive "$ref"; then
    kill -CONT "$pid" 2>/dev/null
    kill -TERM "$pid" 2>/dev/null
    for ((i = 0; i < secs * 10; i++)); do child_alive "$ref" || break; sleep 0.1; done
    if child_alive "$ref"; then
      kill -KILL "$pid" 2>/dev/null
      for ((i = 0; i < 20; i++)); do child_alive "$ref" || break; sleep 0.1; done
    fi
    child_alive "$ref" && { say "RESIDUE: child $pid did not exit after KILL"; rc=1; }
  fi
  for d in $desc; do
    child_alive "$d" || continue
    kill -CONT "${d%%:*}" 2>/dev/null; kill -TERM "${d%%:*}" 2>/dev/null
    for ((i = 0; i < 20; i++)); do child_alive "$d" || break; sleep 0.1; done
    child_alive "$d" && kill -KILL "${d%%:*}" 2>/dev/null
    for ((i = 0; i < 20; i++)); do child_alive "$d" || break; sleep 0.1; done
    child_alive "$d" && { say "RESIDUE: descendant ${d%%:*} of $pid did not exit"; rc=1; }
  done
  return "$rc"
}
# signal_child REF SIG : only if the process is still the one recorded
signal_child() { child_alive "$1" || return 1; kill "-$2" "${1%%:*}" 2>/dev/null; }
# wait_child_exit REF SECS : bounded wait for a process that should end by itself
wait_child_exit() { local i; for ((i = 0; i < ${2:-10} * 10; i++)); do child_alive "$1" || return 0; sleep 0.1; done; return 1; }
# Reap every tracked child. Returns the number still alive.
reap_tracked() {
  local ref left=0
  for ref in "${TRACKED[@]:-}"; do
    [ -n "$ref" ] || continue
    reap_child "$ref" "${1:-3}" || left=$((left + 1))
    child_alive "$ref" || wait "${ref%%:*}" 2>/dev/null
  done
  TRACKED=()
  return "$left"
}
