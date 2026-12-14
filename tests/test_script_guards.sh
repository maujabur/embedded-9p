#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Unprivileged tests of the safety logic in the privileged scripts (M002-R R1,
# M04): ownership of mounts and processes, abort-before-trap, bounded cleanup,
# msize assertions. A stub "sudo" and a fake mountinfo stand in for the real
# thing: nothing is mounted, no sudo is run, no module is loaded.
#
#   tests/test_script_guards.sh [build-dir-with-e9p_synth_server]
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${1:-$ROOT/build}
T=$(mktemp -d "${TMPDIR:-/tmp}/guards.XXXXXX") || exit 2
cleanup_t() { [ -n "${HOLD_PID:-}" ] && kill "$HOLD_PID" 2>/dev/null; rm -rf "$T"; }
trap cleanup_t EXIT
pass=0; fail=0
t_ok()  { pass=$((pass+1)); }
t_bad() { fail=$((fail+1)); echo "FAIL  $1"; }
want()  { if [ "$2" = "$3" ]; then t_ok; else t_bad "$1: got '$2' want '$3'"; fi; }

# ---- stub sudo + fake mountinfo -------------------------------------------
export E9P_TEST_STUBS=1
export MOUNTINFO=$T/mountinfo SUDO=$ROOT/tests/stub_sudo.sh STUB_LOG=$T/sudo.log STUB_NEXT_ID=$T/nextid
SUDO_LOG=$STUB_LOG
echo 100 > "$STUB_NEXT_ID"; : > "$MOUNTINFO"; : > "$SUDO_LOG"
sudo_calls() { grep -c "$1" "$SUDO_LOG"; }
reset_world() { : > "$MOUNTINFO"; : > "$SUDO_LOG"
                unset STUB_MOUNT_FAIL STUB_UMOUNT_FAIL STUB_MOUNT_TWICE STUB_UMOUNT_ALWAYS_FAIL STUB_DESCENDANT; }

say() { LASTSAY="${LASTSAY:-}$*"$'\n'; }
# shellcheck source=tests/lib_mount_owner.sh
. "$ROOT/tests/lib_mount_owner.sh"
# shellcheck source=tests/lib_msize.sh
. "$ROOT/tests/lib_msize.sh"
MNT=/mnt/guard-test
domount() { acquire_mount "$MNT" "$SUDO" timeout -k 2 30 mount -t 9p 127.0.0.1 "$MNT" -o x; }

# 1. pre-existing mount: refuse, touch nothing, register nothing
reset_world; echo "50 29 0:50 / $MNT rw - 9p 127.0.0.1 rw" >> "$MOUNTINFO"
domount; want "busy mount point refused (rc)" "$?" 2
want "no sudo call at all" "$(wc -l < "$SUDO_LOG")" 0
cleanup_mounts; want "cleanup with nothing acquired calls nothing" "$(wc -l < "$SUDO_LOG")" 0
want "the foreign mount is still there" "$(grep -c "$MNT" "$MOUNTINFO")" 1
# a mount BELOW the mount point counts as busy too
reset_world; echo "51 29 0:51 / $MNT/sub rw - tmpfs none rw" >> "$MOUNTINFO"
domount; want "mount below the point refused" "$?" 2

# 2. normal life cycle
reset_world
domount; want "acquire ok" "$?" 0
want "identity registered" "$(mi_identity "$MNT")" "100:0:100:9p"
release_mount "$MNT"; want "release ok" "$?" 0
want "mount gone" "$(mi_count "$MNT")" 0
want "umount was called once" "$(sudo_calls umount)" 1
cleanup_mounts; want "second cleanup is a no-op" "$(sudo_calls umount)" 1

# 2b. a mount that exists but was never acquired is never ours
reset_world; OWNED_MNT=(); OWNED_ORDER=()
echo "50 29 0:50 / $MNT rw - 9p 127.0.0.1 rw" >> "$MOUNTINFO"
release_mount "$MNT"; want "release of a mount we never acquired: nothing to do" "$?" 0
want "and no umount" "$(sudo_calls umount)" 0
force_release_mount "$MNT"; want "force of a mount we never acquired is refused" "$?" 3
want "still no umount" "$(sudo_calls umount)" 0

# 3. failed mount registers nothing
reset_world; STUB_MOUNT_FAIL=1; export STUB_MOUNT_FAIL
domount; want "failed mount rc" "$?" 1
cleanup_mounts; want "nothing to unmount after a failed mount" "$(sudo_calls umount)" 0
unset STUB_MOUNT_FAIL

# 4. identity changed under us: NOT unmounted (someone else's mount now)
reset_world; domount
grep -v " $MNT " "$MOUNTINFO" > "$MOUNTINFO.n"; mv "$MOUNTINFO.n" "$MOUNTINFO"
echo "777 29 0:777 / $MNT rw - 9p 127.0.0.1 rw" >> "$MOUNTINFO"
release_mount "$MNT"; want "different mount at our path: refused (rc)" "$?" 3
want "and no umount was issued" "$(sudo_calls umount)" 0
force_release_mount "$MNT"; want "force refused too" "$?" 3
want "still no umount" "$(sudo_calls umount)" 0
cleanup_mounts; want "cleanup leaves the foreign mount" "$(sudo_calls umount)" 0
want "foreign mount intact" "$(grep -c " $MNT " "$MOUNTINFO")" 1

# 5. our mount vanished by itself: nothing to do, no umount
reset_world; OWNED_MNT=(); OWNED_ORDER=(); domount
: > "$MOUNTINFO"
release_mount "$MNT"; want "already gone: rc 0" "$?" 0
want "no umount for a mount that is gone" "$(sudo_calls umount)" 0

# 6. normal umount fails: forced fallback only on our identity
reset_world; OWNED_MNT=(); OWNED_ORDER=(); domount
STUB_UMOUNT_FAIL=1; export STUB_UMOUNT_FAIL
release_mount "$MNT"; want "umount failure reported" "$?" 1
cleanup_mounts
want "forced/lazy used after the normal attempt failed" "$(sudo_calls 'umount -f -l')" 1
want "mount removed by the recovery" "$(mi_count "$MNT")" 0
unset STUB_UMOUNT_FAIL

# 7. ambiguous result (two mounts appear): not registered, never unmounted
reset_world; OWNED_MNT=(); OWNED_ORDER=(); STUB_MOUNT_TWICE=1; export STUB_MOUNT_TWICE
domount; want "ambiguous mount refused" "$?" 2
cleanup_mounts; want "ambiguous: no umount" "$(sudo_calls umount)" 0
unset STUB_MOUNT_TWICE

# 8. mountinfo with an escaped space in the mount point
reset_world; OWNED_MNT=(); OWNED_ORDER=()
echo '60 29 0:60 / /mnt/my\040dir rw - 9p x rw' >> "$MOUNTINFO"
mount_busy "/mnt/my dir"; want "escaped path recognised" "$?" 0

# 9. child processes: by pid + start time, bounded, never by name
bash -c 'trap "" TERM; exec sleep 60' & CP=$!
child_register REF "$CP"; child_alive "$REF"; want "registered child is alive" "$?" 0
s0=$(date +%s); reap_child "$REF" 1 >/dev/null; s1=$(date +%s)
child_alive "$REF"; want "stubborn child is gone after reap" "$?" 1
[ $((s1 - s0)) -le 6 ] && t_ok || t_bad "reap took $((s1 - s0)) s"
{ wait "$CP"; } 2>/dev/null
sleep 60 & HOLD_PID=$!
reap_child "${HOLD_PID}:1" 1 >/dev/null  # a stale reference (wrong start time)
kill -0 "$HOLD_PID" 2>/dev/null; want "a recycled-pid style reference does not kill the live process" "$?" 0
kill "$HOLD_PID"; wait "$HOLD_PID" 2>/dev/null; HOLD_PID=""
bash -c 'kill -STOP $$; sleep 60' & SP=$!; sleep 0.3
child_register SREF "$SP"; reap_child "$SREF" 2 >/dev/null
child_alive "$SREF"; want "a STOPPED child is resumed and reaped" "$?" 1
{ wait "$SP"; } 2>/dev/null
# resumed first: a stopped child that handles TERM normally leaves at once, so
# the bounded wait is not spent
bash -c 'kill -STOP $$; sleep 60' & SP=$!; sleep 0.3
child_register SREF "$SP"; s0=$(date +%s%N); reap_child "$SREF" 5 >/dev/null; s1=$(date +%s%N)
[ $(( (s1 - s0) / 1000000 )) -lt 2000 ] && t_ok || t_bad "stopped child reap took $(( (s1 - s0) / 1000000 )) ms (CONT first?)"
{ wait "$SP"; } 2>/dev/null

# 10. msize assertions
LOGF=$T/srv.log
srv_log() { printf 'listening on 127.0.0.1:1 server_max_msize=%s fids=64\n  127.0.0.1:2 Tversion msize=%s -> Rversion msize=%s\n' "$1" "$2" "$3" > "$LOGF"; }
mline() { echo "127.0.0.1 /mnt/e9p 9p rw,relatime,access=any,msize=$1,trans=tcp,noextend,port=5640 0 0"; }
srv_log 4096 8192 4096; msize_collect "$LOGF" "$(mline 4096)" 8192
msize_check; want "ESP profile consistent" "$?" 0
EXPECT_NEGOTIATED=4096 msize_check; want "expected 4096 holds" "$?" 0
EXPECT_NEGOTIATED=8192 msize_check; want "expected 8192 is a mismatch" "$?" 1
msize_collect "$LOGF" "$(mline 8192)" 8192
msize_check; want "kernel line disagreeing with the wire fails" "$?" 1
msize_collect "$LOGF" "127.0.0.1 /mnt/e9p 9p rw,trans=tcp 0 0" 8192
msize_check; want "no msize in the mount line = unknown fails" "$?" 1
printf 'no banner here\n' > "$LOGF"; msize_collect "$LOGF" "$(mline 4096)" 8192
msize_check; want "no server evidence = unknown fails" "$?" 1
printf '  127.0.0.1:2 Tversion msize=8192 -> Rversion msize=8192\n' > "$LOGF"; msize_collect "$LOGF" "$(mline 8192)" 8192
msize_check; want "missing server ceiling must not default to the others" "$?" 1
srv_log 4096 4096 4096; msize_collect "$LOGF" "$(mline 4096)" 8192
msize_check; want "wire request different from the mount option fails" "$?" 1
srv_log 8192 8192 8192; msize_collect "$LOGF" "$(mline 8192)" 8192
msize_check; want "default profile consistent" "$?" 0

# ---- M002-D: unreadable mountinfo, descendants, directories, descendants of
# ---- child processes, signals by identity
GOOD_MI=$MOUNTINFO
reset_world; OWNED_MNT=(); OWNED_ORDER=()
MOUNTINFO=$T/does-not-exist domount; want "unreadable mountinfo before mounting: refused" "$?" 2
want "and the mount command was never run" "$(sudo_calls mount)" 0
mount_busy "$MNT"; want "mount_busy on a readable empty file: free" "$?" 1
MOUNTINFO=$T/nope mount_busy "$MNT"; want "mount_busy on an unreadable file is an error, not 'free'" "$?" 2
MOUNTINFO=$T/nope mi_count "$MNT" >/dev/null; want "mi_count on an unreadable file is an error" "$?" 2

# unreadable right after our own mount: not registered, not unmounted
reset_world; OWNED_MNT=(); OWNED_ORDER=()
mount_then_lose() { "$SUDO" timeout -k 2 30 mount -t 9p 127.0.0.1 "$MNT" -o x; mv "$GOOD_MI" "$GOOD_MI.hidden"; }
acquire_mount "$MNT" mount_then_lose; want "mountinfo lost after mounting: ownership unknown" "$?" 2
want "nothing registered" "${#OWNED_ORDER[@]}" 0
cleanup_mounts; want "and nothing unmounted" "$(sudo_calls umount)" 0
mv "$GOOD_MI.hidden" "$GOOD_MI"

# unreadable before the umount: keep the registry, touch nothing
reset_world; OWNED_MNT=(); OWNED_ORDER=(); domount
MOUNTINFO=$T/nope release_mount "$MNT"; want "release with unreadable mountinfo refused" "$?" 3
MOUNTINFO=$T/nope force_release_mount "$MNT"; want "force with unreadable mountinfo refused" "$?" 3
want "no umount issued" "$(sudo_calls umount)" 0
want "still registered" "${#OWNED_ORDER[@]}" 1
release_mount "$MNT"; want "and released normally once readable again" "$?" 0

# a mount below ours that is not ours: refuse every kind of umount
reset_world; OWNED_MNT=(); OWNED_ORDER=(); STUB_DESCENDANT=1; export STUB_DESCENDANT
domount; want "mount with an independent mount below it is acquired" "$?" 0
release_mount "$MNT"; want "plain umount refused: descendant mount" "$?" 3
force_release_mount "$MNT"; want "lazy umount refused: descendant mount" "$?" 3
want "no umount at all" "$(sudo_calls umount)" 0
cleanup_mounts; want "cleanup reports the residue (count)" "$?" 1
want "and still no umount" "$(sudo_calls umount)" 0
unset STUB_DESCENDANT

# ambiguous: the path is mounted but not by us; and a stacked second mount
reset_world; OWNED_MNT=(); OWNED_ORDER=(); domount
echo "888 29 0:888 / $MNT rw - tmpfs none rw" >> "$MOUNTINFO"
release_mount "$MNT"; want "stacked mount at our path: refused" "$?" 3
want "no umount for a stacked path" "$(sudo_calls umount)" 0

# cleanup failure is visible: every umount fails -> residue count
reset_world; OWNED_MNT=(); OWNED_ORDER=(); STUB_UMOUNT_ALWAYS_FAIL=1; export STUB_UMOUNT_ALWAYS_FAIL
domount; cleanup_mounts; want "failed umounts leave a residue" "$?" 1
unset STUB_UMOUNT_ALWAYS_FAIL
cleanup_mounts; want "and a later cleanup removes it" "$?" 0

# directories we create
reset_world; OWNED_DIRS=()
acquire_dir "$T/newdir"; want "acquire_dir creates" "$?" 0
[ -d "$T/newdir" ] && t_ok || t_bad "directory not created"
acquire_dir "$T"; want "an existing directory is not acquired" "${#OWNED_DIRS[@]}" 1
touch "$T/newdir/file"; release_dirs >/dev/null; want "a non-empty directory is reported, not removed" "$?" 1
[ -d "$T/newdir" ] && t_ok || t_bad "non-empty directory removed"
rm "$T/newdir/file"; OWNED_DIRS=("$T/newdir"); release_dirs; want "an empty owned directory is removed" "$?" 0
[ -d "$T/newdir" ] && t_bad "owned directory not removed" || t_ok
OWNED_DIRS=("$MNT"); echo "50 29 0:50 / $MNT rw - 9p x rw" > "$MOUNTINFO"; release_dirs >/dev/null
want "a directory with a mount is never removed" "$?" 1

# children: descendants are reaped, signals go only to the recorded process
bash -c 'bash -c "trap \"\" TERM; exec sleep 60" & wait' & CP=$!
sleep 0.4; child_register REF "$CP"
DESC=$(descendant_refs "$CP")
[ -n "$DESC" ] && t_ok || t_bad "descendant not found"
reap_child "$REF" 1 >/dev/null; want "tree reaped" "$?" 0
for d in $DESC; do child_alive "$d" && t_bad "descendant $d survived" || t_ok; done
{ wait "$CP"; } 2>/dev/null
sleep 60 & HOLD_PID=$!
signal_child "${HOLD_PID}:1" KILL; want "signal_child with a stale identity does nothing" "$?" 1
kill -0 "$HOLD_PID" 2>/dev/null; want "the live process is untouched" "$?" 0
kill "$HOLD_PID"; { wait "$HOLD_PID"; } 2>/dev/null; HOLD_PID=""
track_child 99999999; want "tracking a process that does not exist fails" "$?" 1

# test hooks are refused in a real run
out=$(env -u E9P_TEST_STUBS SUDO=/bin/true "$ROOT/tests/mount_smoke.sh" 2>&1); rc=$?
want "mount_smoke refuses SUDO overrides without E9P_TEST_STUBS" "$rc" 2
[[ $out == *"test hooks"* ]] && t_ok || t_bad "hook refusal message: $out"
out=$(env -u E9P_TEST_STUBS MOUNTINFO=/tmp/x "$ROOT/tests/mount_admission.sh" 2>&1); rc=$?
want "mount_admission refuses MOUNTINFO overrides" "$rc" 2
out=$(env -u E9P_TEST_STUBS PROBE_PREFIX=sudo "$ROOT/tests/mount_smoke.sh" 2>&1); rc=$?
want "a PROBE_PREFIX from the environment is refused" "$rc" 2
reset_world

# ---- 11. the scripts themselves abort before touching anything ------------
SMOKE=$ROOT/tests/mount_smoke.sh; ADM=$ROOT/tests/mount_admission.sh
reset_world; echo "50 29 0:50 / /mnt/e9p rw - 9p 127.0.0.1 rw" >> "$MOUNTINFO"
O1=$T/out1
out=$(OUT=$O1 PORT=1 "$SMOKE" 2>&1); rc=$?
want "mount_smoke: busy mount point -> exit 1" "$rc" 1
[[ $out == *"ABORT: /mnt/e9p is already a mount point"* ]] && t_ok || t_bad "mount_smoke abort message: $out"
want "mount_smoke: no sudo call" "$(wc -l < "$SUDO_LOG")" 0
[ -e "$O1" ] && t_bad "mount_smoke created its output dir before preconditions" || t_ok
want "mount_smoke: the foreign mount is untouched" "$(grep -c ' /mnt/e9p ' "$MOUNTINFO")" 1
out=$(OUT=$T/out2 "$ADM" 2>&1); rc=$?
want "mount_admission: busy mount point -> exit 1" "$rc" 1
[[ $out == *"ABORT: /mnt/e9p is already a mount point"* ]] && t_ok || t_bad "mount_admission abort message: $out"
want "mount_admission: no sudo call" "$(wc -l < "$SUDO_LOG")" 0
reset_world; echo "50 29 0:50 / /mnt/e9p2 rw - 9p 127.0.0.1 rw" >> "$MOUNTINFO"
out=$(OUT=$T/out3 "$ADM" 2>&1); rc=$?
want "mount_admission: the SECOND mount point busy -> exit 1" "$rc" 1
[[ $out == *"/mnt/e9p2 is already a mount point"* ]] && t_ok || t_bad "second point message: $out"
want "mount_admission: second point busy: no sudo call" "$(wc -l < "$SUDO_LOG")" 0

# ======================================================================
# M002-E: counterexamples of the independent review M002-D-R (R1, R2).
# Each one reproduces what the reviewer did, on doubles: no sudo, no mount.
# ======================================================================
reset_world; OWNED_MNT=(); OWNED_ORDER=(); CLEANUP_ANOMALIES=0
KLOG=$T/kill.log; CNT=$T/cnt; SAYLOG=$T/say.log

# ---- R1-a. a descendant is attributed only while the PARENT identity holds
: > "$KLOG"
out=$(
  proc_start() { case $1 in 111) echo 222;; 333) echo 444;; esac; }   # pid 111 is now another process
  descendant_refs() { echo 333:444; }
  kill() { echo "kill $*" >> "$KLOG"; }
  sleep() { :; }
  reap_child 111:100 1 >/dev/null; echo "rc=$? owned=${DESC_OF[111:100]:-none}")
want "foreign parent identity: no signal to anyone (CONT/TERM/KILL)" "$(wc -l < "$KLOG")" 0
want "foreign parent identity: nothing attributed, nothing to report" "$out" "rc=0 owned=none"

: > "$KLOG"; echo 0 > "$CNT"
out=$(
  # the parent is the recorded process when the list is read, another one afterwards
  proc_start() { local n
    case $1 in 111) n=$(cat "$CNT"); echo $((n + 1)) > "$CNT"; [ "$n" -lt 1 ] && echo 100 || echo 222;; 333) echo 444;; esac; }
  descendant_refs() { echo 333:444; }
  kill() { echo "kill $*" >> "$KLOG"; }
  sleep() { :; }
  reap_child 111:100 1 >/dev/null; echo "rc=$? owned=${DESC_OF[111:100]:-none}")
want "parent changed while its descendants were listed: nothing attributed, nothing signalled" "$out/$(wc -l < "$KLOG")" "rc=0 owned=none/0"

# owned references are kept until confirmed gone, and used by identity
: > "$KLOG"
out=$(
  proc_start() { case $1 in 111) echo 100;; 333) echo 444;; esac; }
  descendant_refs() { echo 333:444; }
  kill() { echo "kill $*" >> "$KLOG"; }
  sleep() { :; }
  say() { echo "$*" >> "$SAYLOG"; }
  reap_child 111:100 1; r1=$?
  k1=$(grep -c 'kill -TERM 333' "$KLOG"); o1=${DESC_OF[111:100]:-none}
  # the parent is replaced by another process; our descendant ref is still the same process
  : > "$KLOG"
  proc_start() { case $1 in 111) echo 222;; 333) echo 444;; esac; }
  reap_child 111:100 1; r2=$?
  k2=$(grep -c 'kill -TERM 333' "$KLOG"); p2=$(grep -c ' 111' "$KLOG"); o2=${DESC_OF[111:100]:-none}
  # now the descendant is gone for real
  proc_start() { case $1 in 111) echo 222;; 333) echo 555;; esac; }
  reap_child 111:100 1; r3=$?; o3=${DESC_OF[111:100]:-none}
  echo "$r1 $k1 $o1 | $r2 $k2 $p2 $o2 | $r3 $o3")
want "unkillable descendant: reported, kept; kept ref signalled by identity, foreign parent never; cleared once gone" "$out" "1 1 333:444 | 1 1 0 333:444 | 0 none"

# a real process that survives the attempt stays tracked and is reaped by the next one
out=$(
  command sleep 60 & SP=$!
  child_register R "$SP"; TRACKED=("$R")
  kill() { :; }; sleep() { :; }; say() { :; }
  reap_tracked 1; l1=$?; t1=${#TRACKED[@]}
  unset -f kill sleep
  reap_tracked 1; l2=$?; t2=${#TRACKED[@]}
  child_alive "$R" && alive=alive || alive=gone
  echo "$l1/$t1 $l2/$t2 $alive")
want "reap_tracked keeps what it could not reap and succeeds on retry" "$out" "1/1 0/0 gone"

# A command name with spaces and parentheses must not shift the start-time
# field. The helper sets its OWN comm (/proc/self/comm), signals readiness, runs
# only shell builtins (no external program whose name coreutils could refuse)
# and ends by itself after a bounded time, so cleanup never depends on a signal.
comm_helper() { # COMM READYFILE FIFO : runs in a background bash
  bash -c '
    printf "%s" "$1" > /proc/self/comm 2>/dev/null
    exec 3<>"$3"; : > "$2"
    for _ in $(seq 40); do read -r -t 1 -u 3 _ || true; done' comm_helper "$@" &
  COMM_PID=$!
}
mkfifo "$T/comm.fifo"
for want_comm in 'sp ) x' 'a b) (c d)'; do
  rm -f "$T/comm.ready"
  comm_helper "$want_comm" "$T/comm.ready" "$T/comm.fifo"; CP2=$COMM_PID
  for _ in $(seq 50); do [ -e "$T/comm.ready" ] && break; sleep 0.1; done
  got_comm=$(cat "/proc/$CP2/comm" 2>/dev/null)
  if [ -e "$T/comm.ready" ] && [ "$got_comm" = "$want_comm" ]; then
    t_ok
    child_register CREF "$CP2"; rrc=$?
    want "'$want_comm': the helper is registered" "$rrc" 0
    expect=$(python3 -c "import sys; print(open('/proc/$CP2/stat').read().rsplit(') ',1)[1].split()[19])")
    want "'$want_comm': start time is read after the last ')' of the comm field" "${CREF#*:}" "$expect"
    want "'$want_comm': the stat line really contains the odd name" "$(grep -c -F "($want_comm)" "/proc/$CP2/stat")" 1
    child_alive "$CREF"; want "'$want_comm': alive by identity" "$?" 0
    child_alive "$CP2:1"; want "'$want_comm': a wrong start time is another process" "$?" 1
  else
    t_bad "comm helper not ready or comm not set (ready=$([ -e "$T/comm.ready" ] && echo y || echo n) comm='$got_comm' want='$want_comm')"
  fi
  # bounded cleanup, also after a failure above
  kill "$CP2" 2>/dev/null
  for _ in $(seq 30); do kill -0 "$CP2" 2>/dev/null || break; sleep 0.1; done
  kill -0 "$CP2" 2>/dev/null && { kill -KILL "$CP2" 2>/dev/null; t_bad "comm helper needed KILL"; }
  { wait "$CP2"; } 2>/dev/null
done

# ---- R1-b. directory ownership is by dev/inode
reset_world; OWNED_DIRS=(); OWNED_DIR_ID=()
D=$T/ownd
acquire_dir "$D"; want "owned directory created" "$?" 0
want "its identity is recorded" "$([ -n "${OWNED_DIR_ID[$D]:-}" ] && echo yes)" yes
mv "$D" "$D.moved"; mkdir "$D"           # same path, another directory
: > "$SUDO_LOG"
release_dirs >/dev/null; want "a replaced directory is not removed (rc)" "$?" 1
want "no rmdir was requested" "$(sudo_calls rmdir)" 0
[ -d "$D" ] && [ -d "$D.moved" ] && t_ok || t_bad "evidence (both directories) must be preserved"
want "the entry stays registered" "${#OWNED_DIRS[@]}" 1
rmdir "$D"; ln -s "$T" "$D"              # replaced by a symlink to somewhere else
release_dirs >/dev/null; want "a symlink in its place is not followed or removed" "$?" 1
[ -L "$D" ] && t_ok || t_bad "symlink must remain"
want "no rmdir for the symlink" "$(sudo_calls rmdir)" 0
rm "$D"; mv "$D.moved" "$D"              # the original is back
release_dirs >/dev/null; want "the original directory is removed" "$?" 0
[ -e "$D" ] && t_bad "original directory not removed" || t_ok
want "and it is no longer registered" "${#OWNED_DIRS[@]}/${#OWNED_DIR_ID[@]}" "0/0"
acquire_dir "$D"; rmdir "$D"; : > "$SUDO_LOG"
release_dirs >/dev/null; want "a directory that is already gone: nothing to do, no rmdir" "$?/$(sudo_calls rmdir)" "0/0"
failing_rmdir() { [ "$1" = rmdir ] && return 1; "$ROOT/tests/stub_sudo.sh" "$@"; }
acquire_dir "$D"
SUDO=failing_rmdir release_dirs >/dev/null; want "rmdir failure is propagated" "$?" 1
[ -d "$D" ] && t_ok || t_bad "directory should still exist"
want "and the entry is kept for a later attempt" "${#OWNED_DIRS[@]}" 1
liar_rmdir() { [ "$1" = rmdir ] && { rmdir "$2"; return 1; }; "$ROOT/tests/stub_sudo.sh" "$@"; }
SUDO=liar_rmdir release_dirs >/dev/null; want "rmdir that reports failure although the directory vanished is not a clean removal" "$?" 1
release_dirs >/dev/null; OWNED_DIRS=(); OWNED_DIR_ID=()

# ---- R1-c. bounded waits for the reader
mkdir -p "$T/wb"; OUT=$T/wb; : > "$SAYLOG"
out=$(
  BGPID=111; BGREF=111:100
  wait_child_exit() { return 1; }; reap_child() { return 1; }
  child_alive() { return 0; }
  wait() { echo "wait $*" >> "$T/wait.log"; }
  say() { echo "$*" >> "$SAYLOG"; }
  : > "$T/wait.log"
  wait_bg b 1; echo "rc=$? file=$(cat "$OUT/b.rc") waits=$(wc -l < "$T/wait.log")")
want "reader that cannot be reaped: no unbounded wait, residue reported" "$out" "rc=1 file=residue waits=0"
grep -q 'RESIDUE: reader' "$SAYLOG" && t_ok || t_bad "residue not reported"

command sleep 30 & RP=$!
: > "$KLOG"
out=$(
  BGPID=$RP; BGREF=""
  kill() { echo "kill $*" >> "$KLOG"; builtin kill "$@"; }
  wait() { echo "wait $*" >> "$T/wait.log"; }
  say() { echo "$*" >> "$SAYLOG"; }
  : > "$T/wait.log"
  wait_bg b2 1; echo "rc=$? file=$(cat "$OUT/b2.rc") waits=$(wc -l < "$T/wait.log")")
want "no recorded identity and the pid is alive: not waited for" "$out" "rc=1 file=residue waits=0"
want "and nothing but a 0-signal was sent" "$(grep -vc -- ' -0 ' "$KLOG")" 0
kill "$RP"; { wait "$RP"; } 2>/dev/null

( exit 7 ) & XP=$!; sleep 0.3
out=$(BGPID=$XP; BGREF=""; say() { :; }; wait_bg b3 1; echo "rc=$? file=$(cat "$OUT/b3.rc")")
want "no recorded identity, pid gone: the status is collected" "$out" "rc=0 file=7"
bash -c 'sleep 0.4; exit 3' & XP=$!; child_register XREF "$XP"
BGPID=$XP; BGREF=$XREF; wait_bg b4 5; r4=$?   # main shell: only the shell that started a job can wait for it
want "reader that ends by itself: status recorded" "rc=$r4 file=$(cat "$OUT/b4.rc") ref=${BGREF:-cleared}" "rc=0 file=3 ref=cleared"

# ---- R1-d. uncertain cleanup is never reported as clean
reset_world; OWNED_MNT=(); OWNED_ORDER=(); CLEANUP_ANOMALIES=0; domount
: > "$MOUNTINFO"                            # the mount is no longer listed ...
out=$(mount_descendants() { return 2; }     # ... but whether something is below is unknown
      say() { :; }; cleanup_mounts; echo "rc=$? registered=${#OWNED_ORDER[@]}")
want "mount gone but descendants unreadable: not clean, still registered" "$out" "rc=1 registered=1"
want "and no umount was issued" "$(sudo_calls umount)" 0
cleanup_mounts; want "readable again and nothing there: the entry is dropped" "$?" 0

reset_world; OWNED_MNT=(); OWNED_ORDER=(); CLEANUP_ANOMALIES=0; domount
out=$(timeout() { : > "$MOUNTINFO"; return 32; }   # the command failed but the table is empty
      say() { :; }; release_mount "$MNT"; r=$?; echo "rc=$r anomalies=$CLEANUP_ANOMALIES registered=${#OWNED_ORDER[@]}")
want "umount exits 32 but the mount is gone: failure propagated, no repeat" "$out" "rc=5 anomalies=1 registered=0"
reset_world; OWNED_MNT=(); OWNED_ORDER=(); CLEANUP_ANOMALIES=0; domount
out=$(timeout() { : > "$MOUNTINFO"; return 32; }
      say() { :; }; cleanup_mounts; echo "rc=$?")
want "cleanup_mounts is not clean after such an anomaly" "$out" "rc=1"
reset_world; OWNED_MNT=(); OWNED_ORDER=(); CLEANUP_ANOMALIES=0; domount
out=$(timeout() { : > "$MOUNTINFO"; return 124; }
      say() { :; }; force_release_mount "$MNT"; echo "rc=$? anomalies=$CLEANUP_ANOMALIES")
want "forced umount with a failing command and an empty table is an anomaly too" "$out" "rc=5 anomalies=1"
reset_world; OWNED_MNT=(); OWNED_ORDER=(); CLEANUP_ANOMALIES=0; domount
release_mount "$MNT"; want "a plain successful release is still rc 0" "$?" 0
want "with no anomaly" "$CLEANUP_ANOMALIES" 0

# ---- R2-a. digests: valid and successful at capture and at check
printf 'x' > "$T/digest-file"
want "sha256_file of a file" "$(sha256_file "$T/digest-file")" "$(python3 -c "import hashlib;print(hashlib.sha256(b'x').hexdigest())")"
for bogus in 'return 1' 'echo' 'echo zzz' 'echo 0123abcd  f' 'echo 0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF  f'; do
  ( eval "sha256sum() { $bogus; }"; sha256_file "$T/digest-file" >/dev/null ); want "sha256_file rejects '$bogus'" "$?" 1
done
( sha256sum() { echo "$(printf 'a%.0s' $(seq 64))  f"; return 1; }; sha256_file "$T/digest-file" >/dev/null ); want "sha256_file rejects a failing sha256sum even if it printed a digest" "$?" 1
mkdir -p "$T/rp/bin"; printf '#!/bin/sh\nexit 0\n' > "$T/rp/bin/errno_probe"; chmod 755 "$T/rp/bin/errno_probe"
rpout=$T/rp
PROBE=$rpout/bin/errno_probe; PROBE_SHA=$(sha256_file "$PROBE")
# shellcheck source=tests/lib_root_probe.sh
. "$ROOT/tests/lib_root_probe.sh"
guard() { ( OUT=$rpout; "$@" ); }
reset_world; OWNED_MNT=(); OWNED_ORDER=(); CLEANUP_ANOMALIES=0; domount
for op in "read $MNT/secret" "opendir $MNT/private" "open $MNT/version wronly"; do
  # shellcheck disable=SC2086
  guard root_probe_guard $op; want "guard approves '$op'" "$?" 0
done
guard root_probe_guard read "$MNT/scratch"; want "guard refuses an unlisted operation" "$?" 1
guard root_probe_guard open "$MNT/version" wronly,creat; want "guard refuses the same path with other flags" "$?" 1
guard bash -c ". '$ROOT/tests/lib_mount_owner.sh'; . '$ROOT/tests/lib_root_probe.sh'; PROBE=$PROBE PROBE_SHA='' OUT=$rpout MNT=$MNT; root_probe_guard read $MNT/secret" >/dev/null 2>&1
want "(subshell sanity) a fresh shell without digest cannot approve" "$?" 1
for ref in '' 'abc' 'NOTHEX'; do
  ( PROBE_SHA=$ref; OUT=$rpout; root_probe_guard read "$MNT/secret"; rc=$?; [[ $GUARD_WHY == *"reference digest"* ]] && exit $rc; exit 99 ); want "no valid reference digest ('$ref') refuses before anything else" "$?" 1
done
( sha256sum() { return 1; }; OUT=$rpout; root_probe_guard read "$MNT/secret"; rc=$?; [[ $GUARD_WHY == *"cannot compute"* ]] && exit $rc; exit 99 )
want "sha256sum failing at check time refuses" "$?" 1
( sha256sum() { return 1; }; sha256_file "$PROBE" >/dev/null; ); want "(control) same failure with an empty reference would have matched" "$?" 1
echo "101 100 0:2 / $MNT/secret rw - tmpfs tmpfs rw" >> "$MOUNTINFO"
( OUT=$rpout; root_probe_guard read "$MNT/secret"; rc=$?; [[ $GUARD_WHY == *"below"* ]] && exit $rc; exit 99 )
want "a mount covering the probed object refuses all three probes (read)" "$?" 1
guard root_probe_guard opendir "$MNT/private"; want "(opendir)" "$?" 1
guard root_probe_guard open "$MNT/version" wronly; want "(open wronly)" "$?" 1
grep -v "/secret " "$MOUNTINFO" > "$MOUNTINFO.n"; mv "$MOUNTINFO.n" "$MOUNTINFO"
guard root_probe_guard read "$MNT/secret"; want "the same guard approves again once nothing covers" "$?" 0
( MOUNTINFO=$T/nope; OUT=$rpout; root_probe_guard read "$MNT/secret" ); want "unreadable mountinfo refuses" "$?" 1
cleanup_mounts; reset_world; OWNED_MNT=(); OWNED_ORDER=()

# ---- R2-b. a simulation must be explicitly inert
LIBP=$ROOT/tests/lib_mount_owner.sh
lib_in() { env -i PATH="$PATH" HOME="${HOME:-/}" TMPDIR="${TMPDIR:-/tmp}" "$@" bash -c ". '$LIBP'; echo STUB_MODE=\$STUB_MODE" 2>&1; }
STUB=$ROOT/tests/stub_sudo.sh
out=$(lib_in E9P_TEST_STUBS=1); rc=$?
want "E9P_TEST_STUBS=1 alone (real sudo, real mountinfo): refused" "$rc" 2
[[ $out == *"inert simulation"* ]] && [[ $out != *STUB_MODE=* ]] && t_ok || t_bad "message/exit: $out"
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB"); want "stub sudo but no fake mountinfo: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 MOUNTINFO="$T/mountinfo"); want "fake mountinfo but real sudo: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO=sudo MOUNTINFO="$T/mountinfo"); want "SUDO=sudo with a fake mountinfo: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO=/bin/true MOUNTINFO="$T/mountinfo"); want "some other executable as SUDO: refused" "$?" 2
cp "$STUB" "$T/stub_sudo.sh"
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$T/stub_sudo.sh" MOUNTINFO="$T/mountinfo"); want "a copy named stub_sudo.sh elsewhere: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO=/proc/self/mountinfo); want "stub sudo with the real mountinfo: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO=/proc/1/mountinfo); want "any /proc table: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/no-such-dir/mountinfo"); want "fake table in a missing directory: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/no-such-file"); want "fake table that does not exist: refused" "$?" 2
for alt in //proc/1/mountinfo /proc//1/mountinfo /./proc/self/mountinfo /proc/../proc/self/mountinfo ///proc///self///mountinfo; do
  out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$alt"); rc=$?
  want "spelling of a /proc table '$alt': refused" "$rc" 2
  [[ $out != *STUB_MODE=* ]] && t_ok || t_bad "'$alt' reached STUB_MODE"
done
ln -s /proc/self/mountinfo "$T/alias-proc"
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/alias-proc"); want "symlink in the temp dir to the real mountinfo: refused" "$?" 2
ln -s /proc "$T/alias-procdir"
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/alias-procdir/1/mountinfo"); want "path through a symlinked /proc directory: refused" "$?" 2
ln -s /etc/passwd "$T/alias-etc"
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/alias-etc"); want "symlink to a file outside the temp dir: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO=/etc/passwd); want "regular file outside the temp dir: refused" "$?" 2
mkdir "$T/adir"
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/adir"); want "a directory is not a table: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO=/dev/null); want "/dev/null is not a table: refused" "$?" 2
# accepted spellings use the RESOLVED path
REAL_MI=$(realpath -e "$T/mountinfo")
ln -s "$T/mountinfo" "$T/alias-ok"
for alt in "$T//mountinfo" "$T/./mountinfo" "$T/alias-ok"; do
  out=$(env -i PATH="$PATH" HOME="${HOME:-/}" TMPDIR="${TMPDIR:-/tmp}" E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$alt" bash -c ". '$LIBP'; echo MI=\$MOUNTINFO STUB_MODE=\$STUB_MODE" 2>&1)
  want "valid table spelled '${alt#"$T"}' is accepted and replaced by its resolved path" "$out" "MI=$REAL_MI STUB_MODE=1"
done
ln -s "$STUB" "$T/alias-sudo"
out=$(env -i PATH="$PATH" HOME="${HOME:-/}" TMPDIR="${TMPDIR:-/tmp}" E9P_TEST_STUBS=1 SUDO="$T/alias-sudo" MOUNTINFO="$T/mountinfo" bash -c ". '$LIBP'; echo SUDO=\$SUDO" 2>&1)
want "a symlink to the project stub is accepted and resolved" "$out" "SUDO=$(realpath -e "$STUB")"
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/mountinfo" PROBE_PREFIX=sudo); want "PROBE_PREFIX=sudo in a simulation: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/mountinfo" PROBE_GUARD=true); want "PROBE_GUARD from the environment in a simulation: refused" "$?" 2
out=$(lib_in E9P_TEST_STUBS=1 SUDO="$STUB" MOUNTINFO="$T/mountinfo"); want "stub sudo + fake table: accepted (rc)" "$?" 0
[[ $out == *STUB_MODE=1* ]] && t_ok || t_bad "accepted simulation must set STUB_MODE=1: $out"
# the scripts: no real sudo is ever run when only E9P_TEST_STUBS=1 is set
mkdir -p "$T/fakebin"; printf '#!/bin/sh\necho "REAL SUDO CALLED: $*" >> "%s/realsudo.log"\nexit 1\n' "$T" > "$T/fakebin/sudo"; chmod +x "$T/fakebin/sudo"
: > "$T/realsudo.log"
for scr in mount_smoke.sh mount_admission.sh; do
  out=$(env -i PATH="$T/fakebin:$PATH" HOME="${HOME:-/}" E9P_TEST_STUBS=1 OUT="$T/never-$scr" "$ROOT/tests/$scr" 2>&1); want "$scr with only E9P_TEST_STUBS=1: exit 2" "$?" 2
  [ -e "$T/never-$scr" ] && t_bad "$scr created its output directory" || t_ok
done
want "no sudo executable was run by either script" "$(wc -c < "$T/realsudo.log")" 0
reset_world

# port in use by someone else: abort, no cleanup effect, no sudo
if [ -x "$BUILD/e9p_synth_server" ]; then
  reset_world
  "$BUILD/e9p_synth_server" --port 0 2> "$T/srv.err" & SRV=$!
  for _ in $(seq 50); do grep -q listening "$T/srv.err" && break; sleep 0.1; done
  P=$(sed -n 's/.*listening on [0-9.]*:\([0-9]*\) .*/\1/p' "$T/srv.err")
  out=$(OUT=$T/out4 PORT="$P" "$SMOKE" 2>&1); rc=$?
  want "mount_smoke: port in use -> exit 1" "$rc" 1
  [[ $out == *"TCP port $P is in use"* ]] && t_ok || t_bad "port message: $out"
  want "mount_smoke: port in use: no sudo call" "$(wc -l < "$SUDO_LOG")" 0
  kill -0 "$SRV" 2>/dev/null; want "someone else's server was not touched" "$?" 0
  kill "$SRV"; wait "$SRV" 2>/dev/null
else
  echo "SKIP  port-in-use check: $BUILD/e9p_synth_server not built"
fi

echo "test_script_guards: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
