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
