# SPDX-License-Identifier: MIT
# shellcheck shell=bash
#
# Ownership discipline for privileged test scripts (M002-R finding R1).
#
# Rule: a script may unmount, signal or delete ONLY what it acquired itself and
# can still prove is the same object. Nothing is registered before the
# acquisition succeeded, so a script that exits early (mount point busy, port
# taken, anything unexpected) cleans up NOTHING that existed before it.
#
#   MOUNTINFO  mountinfo file (default /proc/self/mountinfo; tests override)
#   SUDO       privilege wrapper (default sudo; tests override with a stub)
#
# Mounts: identity = "<mount id>:<major:minor>:<fstype>" from mountinfo for the
# one entry at the mount point. A mount id is unique among live mounts, so a
# different mount placed at the same path later has a different identity.
#   mount_busy MNT            0 if ANY mountinfo entry is at or below MNT
#   acquire_mount MNT CMD...  refuse if busy; run CMD; require exactly one new
#                             9p entry at MNT; register its identity
#   release_mount MNT         umount only if the identity still matches and
#                             verify it is gone; 0 ok, 1 umount failed (still
#                             ours), 3 identity differs (NOT touched)
#   force_release_mount MNT   umount -f -l, same identity check; used only
#                             after release_mount failed, never first
#   cleanup_mounts            reverse order: release, then force; reports
#                             anything left; does nothing for an empty registry
#   mounts_left               number of registered mounts still present
MOUNTINFO=${MOUNTINFO:-/proc/self/mountinfo}
SUDO=${SUDO:-sudo}
declare -A OWNED_MNT=()
OWNED_ORDER=()

mi_entries() { # MNT -> "id majmin fstype" per entry exactly at MNT
  awk -v m="$1" '{
    fs=""; for (i = 1; i <= NF; i++) if ($i == "-") { fs = $(i + 1); break }
    mp = $5; gsub(/\\040/, " ", mp)
    if (mp == m) print $1, $3, fs }' "$MOUNTINFO"
}
mi_identity() { # exactly one entry -> "id:majmin:fs"; otherwise nothing
  local e
  e=$(mi_entries "$1")
  [ -n "$e" ] && [ "$(printf '%s\n' "$e" | wc -l)" = 1 ] || return 1
  set -- $e
  printf '%s:%s:%s' "$1" "$2" "$3"
}
mount_busy() {
  awk -v m="$1" '{ mp = $5; gsub(/\\040/, " ", mp)
    if (mp == m || index(mp, m "/") == 1) found = 1 } END { exit !found }' "$MOUNTINFO"
}

acquire_mount() {
  local mnt=$1 id n
  shift
  if mount_busy "$mnt"; then
    say "ABORT: $mnt is already a mount point (or has mounts below it). Not ours: nothing will be mounted, unmounted or modified."
    return 2
  fi
  "$@" || { say "mount command failed; nothing was acquired"; return 1; }
  n=$(mi_entries "$mnt" | wc -l)
  if [ "$n" != 1 ]; then
    say "ABORT: expected exactly one mount at $mnt after mounting, found $n. Ownership is ambiguous: NOT unmounting anything. Inspect by hand."
    return 2
  fi
  id=$(mi_identity "$mnt")
  case $id in
    *:9p) ;;
    *) say "ABORT: the new mount at $mnt is not 9p ($id). Not registering it."; return 2;;
  esac
  OWNED_MNT[$mnt]=$id
  OWNED_ORDER+=("$mnt")
  say "INFO  acquired mount $mnt (identity $id)"
}

_owned_still() { # MNT -> 0 if registered and identity unchanged
  local mnt=$1 now
  [ -n "${OWNED_MNT[$mnt]:-}" ] || return 1
  now=$(mi_identity "$mnt") || return 1
  [ "$now" = "${OWNED_MNT[$mnt]}" ]
}
_forget() {
  local mnt=$1 keep=() m
  unset "OWNED_MNT[$mnt]"
  for m in "${OWNED_ORDER[@]:-}"; do [ -n "$m" ] && [ "$m" != "$mnt" ] && keep+=("$m"); done
  OWNED_ORDER=("${keep[@]:-}")
  [ "${OWNED_ORDER[0]:-}" = "" ] && OWNED_ORDER=()
}

release_mount() {
  local mnt=$1
  [ -n "${OWNED_MNT[$mnt]:-}" ] || return 0              # never ours
  if ! mi_identity "$mnt" >/dev/null; then               # gone already (or stacked)
    if mi_entries "$mnt" | grep -q .; then
      say "ABORT: $mnt now has several mounts; not unmounting."; return 3
    fi
    _forget "$mnt"; return 0
  fi
  if ! _owned_still "$mnt"; then
    say "ABORT: the mount at $mnt is no longer the one this script made (was ${OWNED_MNT[$mnt]}, now $(mi_identity "$mnt")). NOT unmounting it."
    return 3
  fi
  timeout -k 2 20 $SUDO umount "$mnt" >/dev/null 2>&1
  if ! mi_entries "$mnt" | grep -q .; then _forget "$mnt"; return 0; fi
  say "WARN  umount $mnt did not remove the mount"
  return 1
}

force_release_mount() {
  local mnt=$1
  _owned_still "$mnt" || { say "ABORT: not forcing: $mnt is not (or no longer) our mount."; return 3; }
  say "WARN  recovery: lazy/forced umount of OUR mount $mnt (normal umount failed)"
  timeout -k 2 20 $SUDO umount -f -l "$mnt" >/dev/null 2>&1
  if ! mi_entries "$mnt" | grep -q .; then _forget "$mnt"; return 0; fi
  return 1
}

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

# ---- child processes: only by recorded identity, always bounded -------------
# child_register VAR PID : remember pid + start time (pid reuse protection)
proc_start() { awk '{print $22}' "/proc/$1/stat" 2>/dev/null; }
child_register() { local st; st=$(proc_start "$2") || return 1
                   [ -n "$st" ] || return 1
                   printf -v "$1" '%s:%s' "$2" "$st"; }
child_alive() { local pid=${1%%:*} st=${1#*:}; [ "$(proc_start "$pid")" = "$st" ]; }
# reap CHILD SECS : CONT, TERM, wait up to SECS, then KILL; reports a residue
reap_child() {
  local ref=$1 secs=${2:-3} pid i
  [ -n "$ref" ] || return 0
  pid=${ref%%:*}
  child_alive "$ref" || return 0
  kill -CONT "$pid" 2>/dev/null
  kill -TERM "$pid" 2>/dev/null
  for ((i = 0; i < secs * 10; i++)); do child_alive "$ref" || return 0; sleep 0.1; done
  kill -KILL "$pid" 2>/dev/null
  for ((i = 0; i < 20; i++)); do child_alive "$ref" || return 0; sleep 0.1; done
  say "RESIDUE: child $pid did not exit after KILL"
  return 1
}
