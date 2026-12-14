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
# replace them. They are honoured ONLY when E9P_TEST_STUBS=1, and then ONLY if
# the run is demonstrably inert (M002-E): SUDO must be this repository's
# tests/stub_sudo.sh (same file, not a name that merely looks like it), and
# MOUNTINFO must be an existing regular file, owned by the caller, whose
# RESOLVED path (symlinks and repeated slashes removed) lies inside the test
# temporary directory (TMPDIR, default /tmp); the resolved paths are the ones used. Setting
# E9P_TEST_STUBS=1 alone, or with a real sudo or the real mountinfo, aborts.
# Without E9P_TEST_STUBS=1 any other value aborts the script and the real
# "sudo" and /proc/self/mountinfo are used. A stub run announces itself.
E9P_LIB_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
if [ "${E9P_TEST_STUBS:-0}" = 1 ]; then
  _stub_why=""
  _stub_tmp=$(realpath -e -- "${TMPDIR:-/tmp}" 2>/dev/null) || _stub_tmp=""
  if [ -z "${SUDO:-}" ] || ! _stub_sudo=$(realpath -e -- "$SUDO" 2>/dev/null) ||
     [ ! -x "$_stub_sudo" ] || ! [ "$_stub_sudo" -ef "$E9P_LIB_DIR/stub_sudo.sh" ]; then
    _stub_why="SUDO must be tests/stub_sudo.sh (got '${SUDO:-}')"
  elif [ -z "${MOUNTINFO:-}" ]; then
    _stub_why="MOUNTINFO must name a fake mount table"
  elif [ -z "$_stub_tmp" ] || ! _stub_mi=$(realpath -e -- "$MOUNTINFO" 2>/dev/null); then
    _stub_why="MOUNTINFO '$MOUNTINFO' does not exist: the fake table must be created by the test first"
  elif [ ! -f "$_stub_mi" ] || [ -L "$_stub_mi" ] || [ "$_stub_mi" -ef /proc/self/mountinfo ]; then
    _stub_why="MOUNTINFO '$MOUNTINFO' (resolved: $_stub_mi) is not a regular file"
  elif [[ $_stub_mi != "$_stub_tmp"/* ]] || [[ $_stub_mi == /proc/* || $_stub_mi == /sys/* || $_stub_mi == /dev/* ]]; then
    _stub_why="MOUNTINFO '$MOUNTINFO' (resolved: $_stub_mi) is not inside the test temporary directory $_stub_tmp"
  elif [ "$(stat -c %u -- "$_stub_mi" 2>/dev/null)" != "$(id -u)" ]; then
    _stub_why="MOUNTINFO '$_stub_mi' is not owned by the user running the test"
  elif { [ -n "${PROBE_PREFIX:-}" ] && [ "$PROBE_PREFIX" != "$SUDO" ]; } || [ -n "${PROBE_GUARD:-}" ]; then
    _stub_why="PROBE_PREFIX/PROBE_GUARD from the environment are not allowed in a simulation"
  fi
  if [ -n "$_stub_why" ]; then
    echo "ABORT: E9P_TEST_STUBS=1 requires an inert simulation: $_stub_why. Nothing was run." >&2
    exit 2
  fi
  # use ONLY the validated, resolved paths from here on
  SUDO=$_stub_sudo
  MOUNTINFO=$_stub_mi
  unset _stub_why _stub_tmp _stub_sudo _stub_mi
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
declare -A OWNED_DIR_ID=()      # directory -> "dev:inode" recorded when WE created it
TRACKED=()
declare -A DESC_OF=()           # recorded child ref -> owned descendant refs (space separated)
CLEANUP_ANOMALIES=0             # umount/rmdir calls whose outcome contradicted their exit status

# sha256_file FILE : prints the digest; fails unless sha256sum succeeded AND
# produced exactly 64 hexadecimal digits. An empty or garbled reference must
# never be mistaken for a value that later "matches".
sha256_file() {
  local o
  o=$(sha256sum -- "$1" 2>/dev/null) || return 1
  o=${o%% *}
  [[ $o =~ ^[0-9a-f]{64}$ ]] || return 1
  printf '%s' "$o"
}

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
    case $rc in
      0) PRE_WHY="$mnt has mounts below it but is not itself mounted"; return 3;;
      1) return 4;;                                   # readable and nothing there: gone
      *) PRE_WHY="mountinfo is unreadable"; return 3;; # NOT evidence that it is gone
    esac
  fi
  _owned_still "$mnt" || return 3
  mount_descendants "$mnt"; rc=$?
  case $rc in
    0) PRE_WHY="mounts exist below $mnt that are not ours"; return 3;;
    2) PRE_WHY="mountinfo is unreadable"; return 3;;
  esac
  return 0
}

# Outcome of an umount command, judged by BOTH its exit status and mountinfo.
# _umount_outcome MNT CMD_RC -> 0 released, 1 still mounted, 3 unknown, 5 gone
# although the command reported failure (absent resource != successful action:
# the registry entry is dropped so nothing is repeated, but the anomaly is
# counted and reported, and cleanup_mounts fails because of it).
_umount_outcome() {
  local mnt=$1 crc=$2 n
  n=$(mi_count "$mnt") || { say "ABORT: cannot confirm the outcome of umount $mnt (mountinfo unreadable); keeping it registered"; return 3; }
  if [ "$n" != 0 ]; then return 1; fi
  _forget "$mnt"
  if [ "$crc" != 0 ]; then
    CLEANUP_ANOMALIES=$((CLEANUP_ANOMALIES + 1))
    say "RESIDUE: umount $mnt exited $crc yet the mount is gone; not counted as a clean release (uncertain: inspect by hand)"
    return 5
  fi
  return 0
}

# 0 released, 1 umount failed (still ours), 3 refused: NOTHING was touched,
# 5 gone, but the umount command reported failure (see _umount_outcome)
release_mount() {
  local mnt=$1 rc crc
  [ -n "${OWNED_MNT[$mnt]:-}" ] || return 0              # never ours
  _umount_preflight "$mnt"; rc=$?
  case $rc in
    4) _forget "$mnt"; return 0;;
    3) say "ABORT: not unmounting $mnt: $PRE_WHY"; return 3;;
  esac
  timeout -k 2 20 $SUDO umount "$mnt" >/dev/null 2>&1; crc=$?
  _umount_outcome "$mnt" "$crc"; rc=$?
  [ "$rc" = 1 ] && say "WARN  umount $mnt did not remove the mount"
  return "$rc"
}

# Lazy/forced detach of OUR mount: same preflight, never the first attempt
force_release_mount() {
  local mnt=$1 rc crc
  _umount_preflight "$mnt"; rc=$?
  case $rc in
    4) _forget "$mnt"; return 0;;
    3) say "ABORT: not forcing $mnt: $PRE_WHY"; return 3;;
  esac
  say "WARN  recovery: lazy/forced umount of OUR mount $mnt (identity ${OWNED_MNT[$mnt]})"
  timeout -k 2 20 $SUDO umount -f -l "$mnt" >/dev/null 2>&1; crc=$?
  _umount_outcome "$mnt" "$crc"
}

# Returns the number of registered mounts still present PLUS the anomalies
# recorded so far (0 = clean and certain).
cleanup_mounts() {
  local i mnt rc left
  for ((i = ${#OWNED_ORDER[@]} - 1; i >= 0; i--)); do
    mnt=${OWNED_ORDER[$i]:-}
    [ -n "$mnt" ] || continue
    release_mount "$mnt"; rc=$?
    if [ "$rc" = 1 ]; then force_release_mount "$mnt"; fi
  done
  mounts_left; left=$?
  return $((left + CLEANUP_ANOMALIES))
}
mounts_left() { local n=0 m; for m in "${OWNED_ORDER[@]:-}"; do [ -n "$m" ] && n=$((n + 1)); done
                [ "$n" -eq 0 ] || say "RESIDUE: $n mount(s) of this run are still present: ${OWNED_ORDER[*]}"
                return "$n"; }

# ---- directories we created ------------------------------------------------
# A directory is ours only if $SUDO mkdir created it just now; its dev:inode is
# recorded and must be the same one that is removed later. A path that was
# replaced meanwhile (renamed away and recreated, symlinked) is evidence of
# somebody else: it is neither removed nor forgotten.
dir_identity() { [ -d "$1" ] && [ ! -L "$1" ] && stat -c '%d:%i' -- "$1" 2>/dev/null; }
acquire_dir() {
  local d=$1 id
  [ -d "$d" ] && return 0
  $SUDO mkdir "$d" || { say "ABORT: cannot create $d"; return 1; }
  [ -d "$d" ] || { say "ABORT: mkdir reported success but $d does not exist"; return 1; }
  id=$(dir_identity "$d") || { say "RESIDUE: created $d but cannot establish its identity (symlink or unreadable); not registered, not removed"; return 1; }
  OWNED_DIRS+=("$d")
  OWNED_DIR_ID[$d]=$id
}
# Removes only directories we created, only if no mount is at or below them,
# only while the path still holds the directory we created. Returns the number
# of problems; every directory not confirmed removed stays registered.
release_dirs() {
  local d rc bad=0 keep=() id now rrc
  for d in "${OWNED_DIRS[@]:-}"; do
    [ -n "$d" ] || continue
    mount_busy "$d"; rc=$?
    if [ "$rc" != 1 ]; then say "RESIDUE: not removing $d (mount present or mountinfo unreadable)"; keep+=("$d"); bad=$((bad + 1)); continue; fi
    id=${OWNED_DIR_ID[$d]:-}
    if [ -z "$id" ]; then say "RESIDUE: not removing $d (no recorded identity: not provably ours)"; keep+=("$d"); bad=$((bad + 1)); continue; fi
    if [ ! -e "$d" ] && [ ! -L "$d" ]; then say "INFO  $d is already gone; nothing to remove"; unset "OWNED_DIR_ID[$d]"; continue; fi
    now=$(dir_identity "$d") || { say "RESIDUE: not removing $d (it is no longer a plain directory)"; keep+=("$d"); bad=$((bad + 1)); continue; }
    if [ "$now" != "$id" ]; then
      say "RESIDUE: not removing $d: it was replaced (created as $id, now $now); evidence preserved"
      keep+=("$d"); bad=$((bad + 1)); continue
    fi
    $SUDO rmdir "$d" 2>/dev/null; rrc=$?
    if [ -e "$d" ] || [ -L "$d" ]; then
      say "RESIDUE: $d could not be removed (rmdir exit $rrc)"; keep+=("$d"); bad=$((bad + 1))
    elif [ "$rrc" != 0 ]; then
      say "RESIDUE: rmdir $d exited $rrc yet the directory is gone; uncertain, not counted as a clean removal"
      unset "OWNED_DIR_ID[$d]"; bad=$((bad + 1))
    else
      unset "OWNED_DIR_ID[$d]"
    fi
  done
  OWNED_DIRS=("${keep[@]+"${keep[@]}"}")
  return "$bad"
}

# ---- processes: only by recorded identity, always bounded -------------------
# /proc/PID/stat is "pid (comm) state ppid ..." and comm may contain spaces and
# parentheses: everything is read AFTER the last ") ". Fields counted from the
# state (field 3 of stat) as 0: ppid is [1], starttime (field 22) is [19].
_proc_field() { # PID INDEX
  local s a
  s=$(cat "/proc/$1/stat" 2>/dev/null) || return 1
  s=${s##*) }
  read -ra a <<< "$s"
  [ -n "${a[$2]:-}" ] || return 1
  printf '%s' "${a[$2]}"
}
proc_start() { local v; v=$(_proc_field "$1" 19) && [[ $v =~ ^[0-9]+$ ]] && printf '%s' "$v"; }
proc_ppid()  { local v; v=$(_proc_field "$1" 1)  && [[ $v =~ ^[0-9]+$ ]] && printf '%s' "$v"; }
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
# links, never by name), parents before children. Each one is confirmed by its
# own /proc parent link against the set already accepted, so a pid that was
# recycled between the listing and the lookup is not attributed. Fails (rc 2)
# when the process list cannot be read: "no descendants" must be a fact, not a
# failure.
descendant_refs() {
  local root=$1 pid st pp lst
  local -A acc=()
  acc[$root]=1
  lst=$(ps -e -o pid=,ppid= 2>/dev/null) || return 2
  [ -n "$lst" ] || return 2
  while read -r pid _; do
    st=$(proc_start "$pid") || continue
    pp=$(proc_ppid "$pid") || continue
    [ -n "${acc[$pp]:-}" ] || continue
    acc[$pid]=1
    echo "$pid:$st"
  done < <(printf '%s\n' "$lst" | awk -v r="$root" '
    { par[$1] = $2; pids[NR] = $1; n = NR }
    END { do { added = 0
                for (i = 1; i <= n; i++) { p = pids[i]
                  if (!(p in seen) && (par[p] == r || (par[p] in seen))) { seen[p] = 1; print p, par[p]; added = 1 } }
              } while (added) }')
}
# signal_child REF SIG : only if the process is still the one recorded
signal_child() { child_alive "$1" || return 1; kill "-$2" "${1%%:*}" 2>/dev/null; }
# wait_child_exit REF SECS : bounded wait for a process that should end by itself
wait_child_exit() { local i; for ((i = 0; i < ${2:-10} * 10; i++)); do child_alive "$1" || return 0; sleep 0.1; done; return 1; }
# collect_child PID : fetch the exit status of a child THIS shell started and
# that is already known to be gone. Never blocks: when something now occupies
# the pid (a recycled pid, possibly another job of ours) it does nothing.
# Prints nothing; the status is left in COLLECTED_RC (empty if not collected).
collect_child() {
  COLLECTED_RC=""
  kill -0 "$1" 2>/dev/null && return 1
  wait "$1" 2>/dev/null; COLLECTED_RC=$?
  return 0
}
# _reap_one REF SECS : CONT, TERM, bounded wait, KILL, bounded wait, one
# process, only by identity. rc 0 = gone (or never the recorded process), 1 = alive.
_reap_one() {
  local ref=$1 secs=$2 i
  child_alive "$ref" || return 0
  signal_child "$ref" CONT; signal_child "$ref" TERM
  for ((i = 0; i < secs * 10; i++)); do child_alive "$ref" || return 0; sleep 0.1; done
  signal_child "$ref" KILL
  for ((i = 0; i < 20; i++)); do child_alive "$ref" || return 0; sleep 0.1; done
  child_alive "$ref" && return 1
  return 0
}
# reap_child REF SECS : the recorded process, then the descendants this library
# attributed to it. Attribution happens ONLY while the parent identity is
# verified, both before and after the process list is read; anything listed
# under a pid whose recorded identity no longer holds belongs to somebody else
# and is never signalled. Attributed descendants are kept (DESC_OF) until they
# are confirmed gone, so a failed attempt can be repeated by identity, even
# after the parent has exited. rc 0 = everything owned is gone, 1 = something
# owned may still be alive or the descendants could not be enumerated
# (RESIDUE reported). Never blocks.
reap_child() {
  local ref=$1 secs=${2:-3} pid d rc=0 found erc known keep=()
  [ -n "$ref" ] || return 0
  pid=${ref%%:*}
  if child_alive "$ref"; then
    found=$(descendant_refs "$pid"); erc=$?
    if [ "$erc" != 0 ]; then
      say "RESIDUE: cannot list the descendants of $pid; their absence is not established"
      rc=1
    elif child_alive "$ref"; then
      known=${DESC_OF[$ref]:-}
      for d in $found; do
        case " $known " in *" $d "*) ;; *) known="$known $d";; esac
      done
      DESC_OF[$ref]=${known# }
    else
      say "INFO  $pid changed identity while its descendants were listed; none attributed"
    fi
  fi
  _reap_one "$ref" "$secs" || { say "RESIDUE: child $pid did not exit after KILL"; rc=1; }
  for d in ${DESC_OF[$ref]:-}; do
    if _reap_one "$d" 2; then continue; fi
    say "RESIDUE: descendant ${d%%:*} of $pid did not exit"
    keep+=("$d"); rc=1
  done
  if [ "${#keep[@]}" -gt 0 ]; then DESC_OF[$ref]="${keep[*]}"; else unset "DESC_OF[$ref]"; fi
  return "$rc"
}
# wait_bg STEM [SECS] : the reader started by bg_cat (BGPID, BGREF, OUT). Waits
# a bounded time for it to end by itself, records rc and end time under
# $OUT/STEM.{rc,t}; else reaps it. A reader that cannot be shown to be gone is
# NEVER waited for (wait has no bound) and is not forgotten: it stays tracked
# and the result is "residue". rc 0 = ended and collected, 1 = residue.
wait_bg() {
  local stem=$1 secs=${2:-10}
  if [ -z "${BGREF:-}" ]; then
    # no identity could be recorded: only a pid that no longer exists is safe to wait for
    if collect_child "$BGPID"; then echo "$COLLECTED_RC" > "$OUT/$stem.rc"; mono_ms > "$OUT/$stem.t"; return 0; fi
    say "RESIDUE: reader $BGPID has no recorded identity and the pid is still in use; not waiting, not signalling"
    echo residue > "$OUT/$stem.rc"; mono_ms > "$OUT/$stem.t"; return 1
  fi
  if wait_child_exit "$BGREF" "$secs"; then
    collect_child "${BGREF%%:*}"; echo "${COLLECTED_RC:-unknown}" > "$OUT/$stem.rc"; mono_ms > "$OUT/$stem.t"
  elif reap_child "$BGREF" 3; then
    collect_child "${BGREF%%:*}"; echo killed > "$OUT/$stem.rc"; mono_ms > "$OUT/$stem.t"
  else
    say "RESIDUE: reader ${BGREF%%:*} still alive after the bounded wait and the reap; left tracked"
    echo residue > "$OUT/$stem.rc"; mono_ms > "$OUT/$stem.t"
    return 1
  fi
  BGREF=""
}
# Reap every tracked child. Returns the number NOT confirmed gone; those stay
# tracked (a later call, or the teardown, tries again by identity).
reap_tracked() {
  local ref left=0 keep=()
  for ref in "${TRACKED[@]:-}"; do
    [ -n "$ref" ] || continue
    if reap_child "$ref" "${1:-3}"; then
      collect_child "${ref%%:*}"
    else
      left=$((left + 1)); keep+=("$ref")
    fi
  done
  TRACKED=("${keep[@]+"${keep[@]}"}")
  return "$left"
}
