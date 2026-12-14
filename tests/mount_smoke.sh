#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Linux v9fs mount validation of the synthetic server (issue #2).
#
# This is the test that counts: it mounts the server with the kernel 9p
# client and drives it through ordinary tools. It needs root for modprobe,
# mount and umount only (the script calls sudo for those three). See
# docs/linux-mount.md.
#
#   tests/mount_smoke.sh [-o EXTRA_MOUNT_OPTS] [-p functional|recovery]
#
# Phases: "functional" (default) is the ordinary test list; "recovery" kills,
# stops and restarts the server under a live mount and times what happens;
# "length" checks reported sizes against append, truncate, tail, tail -f, cp.
# Add --no-length to SERVER_ARGS to run the same phase against a provider
# without the length callback (the pre-P1 behaviour); results are then only
# recorded, not judged.
#
# Phase "m002" is the post-M001/M002 validation list (setup window, established
# idle, M001-R cases, invalid names); see docs/linux-mount-m002.md. Run it with
# SERVER_ARGS containing --setup-ms 3000 so that the window is short.
#
# Negative tests (expect_errno) pass only for the INTENDED errno, with server
# evidence, a surviving session and unchanged state: a timeout, a disconnect or
# a local failure can no longer pass as "expected denial" (audit C10). The
# oracle is unit-tested without privileges by tests/test_errno_oracle.sh.
#
# Environment: PORT (default 5640), MNT (default /mnt/e9p), OUT (log dir).
# Exit status: 0 only if every check passed.
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tests/lib_errno_oracle.sh"
. "$ROOT/tests/lib_env.sh"
PORT=${PORT:-5640}
MNT=${MNT:-/mnt/e9p}
OUT=${OUT:-$ROOT/build/mount-run}
BIN=$ROOT/build/plain/e9p_synth_server
EXTRA=""
PHASE=functional
MSIZE=${MSIZE:-8192}
SERVER_ARGS=${SERVER_ARGS:-"--conns 4 --waiting 1 --grace-ms 3000"}
while getopts "o:p:" o; do case $o in o) EXTRA=",$OPTARG";; p) PHASE=$OPTARG;; *) exit 2;; esac; done
case $PHASE in functional|recovery|length|m002) ;; *) echo "bad phase"; exit 2;; esac

LEN_ON=1; case "$SERVER_ARGS" in *--no-length*) LEN_ON=0;; esac
MOUNT_OPTS="trans=tcp,port=$PORT,version=9p2000,cache=none,msize=$MSIZE$EXTRA"
pass=0; fail=0; SPID=""
mkdir -p "$OUT"; : > "$OUT/results.txt"
LOG=$OUT/server.log           # server -v log: Rerror/admit evidence for the oracle
# shellcheck disable=SC2034  # read by tests/lib_errno_oracle.sh
PROBE=$ROOT/build/plain/errno_probe

say()   { printf '%s\n' "$*" | tee -a "$OUT/results.txt"; }
ok()    { pass=$((pass+1)); say "PASS  $1"; }
bad()   { fail=$((fail+1)); say "FAIL  $1${2:+  [$2]}"; }
# run CMD with a 30 s limit (shell functions cannot go through timeout)
run()   { if declare -F "$1" >/dev/null; then "$@"; else timeout 30 "$@"; fi; }
# check DESC CMD...   passes when the command exits 0
check() { local d=$1 out; shift
          if out=$(run "$@" 2>&1); then ok "$d"; else bad "$d" "${out//$'\n'/ | }"; return 1; fi; }
# Negative tests use expect_errno/observe_errno (tests/lib_errno_oracle.sh);
# the old refuse(), which accepted ANY failure including timeouts, is gone.
alive() { [ "$(timeout 10 cat "$MNT/version" 2>/dev/null)" = "embedded-9p synth 0" ]; }
# shellcheck disable=SC2034  # read by tests/lib_errno_oracle.sh
ALIVE=alive
# Every test below writes: never let one run outside a real 9p mount.
require_mounted() { grep -q " $MNT 9p " /proc/mounts || { say "ABORT: $MNT is not a 9p mount"; exit 1; }; }
eq()    { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1" "got '$2' want '$3'"; fi; }

start_server() {
  "$BIN" --port "$PORT" $SERVER_ARGS -v 2>>"$OUT/server.log" &
  SPID=$!
  for _ in $(seq 50); do (exec 3<>/dev/tcp/127.0.0.1/$PORT) 2>/dev/null && return 0; sleep 0.1; done
  return 1
}
stop_server() { [ -n "$SPID" ] || return 0
                kill -CONT "$SPID" 2>/dev/null; kill "$SPID" 2>/dev/null
                for _ in $(seq 30); do kill -0 "$SPID" 2>/dev/null || break; sleep 0.1; done
                kill -9 "$SPID" 2>/dev/null; wait "$SPID" 2>/dev/null; SPID=""; }
do_mount()  { sudo timeout 30 mount -t 9p 127.0.0.1 "$MNT" -o "$MOUNT_OPTS"; }
do_umount() { sudo umount "$MNT"; }
# Normal umount first; forced/lazy only as recovery.
cleanup()   { exec 9<&- 8<&-
              if grep -q " $MNT 9p " /proc/mounts; then
                timeout 15 sudo umount "$MNT" 2>/dev/null || sudo umount -f -l "$MNT" 2>/dev/null
              fi
              stop_server; }
trap cleanup EXIT
trap 'exit 130' INT TERM

# Preconditions: nothing mounted or present at $MNT, port free.
if grep -q " $MNT " /proc/mounts; then echo "$MNT is already a mount point"; exit 1; fi
if [ -d "$MNT" ] && [ -n "$(ls -A "$MNT" 2>/dev/null)" ]; then echo "$MNT is not empty"; exit 1; fi
if ss -ltn | grep -q ":$PORT "; then echo "TCP port $PORT is in use"; exit 1; fi
make -C "$ROOT" BUILD=build/plain CFLAGS="-O2 -g" server errno_probe >/dev/null || { echo "build failed"; exit 1; }

say "== environment"
record_env
say "phase:  $PHASE"
say "mount:  mount -t 9p 127.0.0.1 $MNT -o $MOUNT_OPTS"
say "server: $BIN --port $PORT $SERVER_ARGS"
sudo modprobe 9pnet_fd && sudo modprobe 9p || { say "cannot load 9p modules"; exit 1; }
sudo mkdir -p "$MNT"
: > "$OUT/server.log"
start_server || { say "server did not start"; exit 1; }

say "== mount"
check "mount" do_mount || exit 1
say "$(grep " $MNT " /proc/mounts)"
require_mounted
ok "mount appears as 9p"
# M04: three different msize values, never conflated. The kernel rewrites its
# msize option to the NEGOTIATED value, so /proc/mounts is the effective one.
SERVER_MAX=$(sed -n 's/.*server_max_msize=\([0-9]*\).*/\1/p' "$OUT/server.log" | head -n 1)
NEGOTIATED=$(grep " $MNT 9p " /proc/mounts | sed -n 's/.*[ ,]msize=\([0-9]*\).*/\1/p' | head -n 1)
MSIZE_DESC="client_requested_msize=$MSIZE server_max_msize=${SERVER_MAX:-unknown} negotiated_msize=${NEGOTIATED:-unknown}"
say "INFO  $MSIZE_DESC"
say "INFO  effective mount options: $(grep " $MNT 9p " /proc/mounts | cut -d' ' -f4)"
say "INFO  server settings: $(grep -m1 '^listening on\|listening on' "$OUT/server.log")"

if [ "$PHASE" = functional ]; then
say "== ls / stat"
eq "ls root" "$(ls "$MNT" | tr '\n' ' ')" "gpio pattern private scratch secret sink status version "
check "ls -l" ls -l "$MNT"
ls -l "$MNT" >> "$OUT/results.txt" 2>&1
eq "ls gpio" "$(ls "$MNT/gpio" | tr '\n' ' ')" "button led "
check "ls -la" ls -la "$MNT"
check "stat file" stat "$MNT/version"
stat "$MNT/version" "$MNT/status" "$MNT/gpio" >> "$OUT/results.txt" 2>&1
eq "stat type of dir" "$(stat -c %F "$MNT/gpio")" "directory"
eq "stat perms version" "$(stat -c %a "$MNT/version")" "444"
eq "stat size of version" "$(stat -c %s "$MNT/version")" "$([ $LEN_ON = 1 ] && echo 20 || echo 0)"

say "INFO  status after ls/stat: $(cat "$MNT/status")"
say "== cat (declared length 0)"
eq "cat version" "$(cat "$MNT/version")" "embedded-9p synth 0"
eq "cat status is one 62-byte line" "$(cat "$MNT/status" | wc -c)" "62"
eq "cat led" "$(cat "$MNT/gpio/led")" "0"
eq "cat button" "$(cat "$MNT/gpio/button")" "0"
exp=$(python3 -c '
import sys
sys.stdout.buffer.write(bytes(((o*31) ^ (o>>8) ^ (o>>16)) & 0xff for o in range(1<<20)))' | md5sum | cut -d' ' -f1)
eq "cat pattern 1 MiB md5" "$(cat "$MNT/pattern" | md5sum | cut -d' ' -f1)" "$exp"
n0=$(grep -c "T116" "$OUT/server.log")
cat "$MNT/pattern" > /dev/null
say "INFO  1 MiB cat took $(( $(grep -c "T116" "$OUT/server.log") - n0 )) Tread frames ($MSIZE_DESC)"
n0=$(grep -c "T116" "$OUT/server.log")
dd if="$MNT/pattern" of=/dev/null bs=1M 2>/dev/null
say "INFO  dd bs=1M took $(( $(grep -c "T116" "$OUT/server.log") - n0 )) Tread frames ($MSIZE_DESC)"
t0=$(date +%s.%N); cat "$MNT/pattern" >/dev/null; t1=$(date +%s.%N)
say "INFO  1 MiB cat wall time: $(echo "$t1 - $t0" | bc) s ($MSIZE_DESC)"
eq "dd bs=512 pattern md5" "$(dd if="$MNT/pattern" bs=512 2>/dev/null | md5sum | cut -d' ' -f1)" "$exp"
eq "dd bs=1M pattern md5" "$(dd if="$MNT/pattern" bs=1M 2>/dev/null | md5sum | cut -d' ' -f1)" "$exp"
eq "dd bs=7 count=3 skip=2 (offset reads)" "$(dd if="$MNT/version" bs=7 skip=2 count=3 2>/dev/null)" "$(printf 'embedded-9p synth 0\n' | dd bs=7 skip=2 count=3 2>/dev/null)"

say "== writes"
check "echo 1 > led" bash -c "echo 1 > '$MNT/gpio/led'"
eq "led reads back 1" "$(cat "$MNT/gpio/led")" "1"
check "echo 0 > led" bash -c "echo 0 > '$MNT/gpio/led'"
eq "led reads back 0" "$(cat "$MNT/gpio/led")" "0"
# The kernel maps the server's "Invalid argument" to EIO (measured, kernel
# 6.12, docs/results/functional-64fids.txt); the Rerror text in the server log
# is what ties that EIO to the server's refusal and not to a failed link.
STATE_CMD='cat "$MNT/gpio/led"' expect_errno "echo 2 > led is rejected" EIO "Invalid argument" open "$MNT/gpio/led" wronly,trunc $'2\n'
eq "led unchanged after bad write" "$(cat "$MNT/gpio/led")" "0"
check "echo hello > scratch" bash -c "echo hello > '$MNT/scratch'"
eq "scratch reads back" "$(cat "$MNT/scratch")" "hello"
check "overwrite shorter (O_TRUNC)" bash -c "echo hi > '$MNT/scratch'"
eq "scratch after truncating rewrite" "$(cat "$MNT/scratch")" "hi"
check "append >> scratch" bash -c "echo more >> '$MNT/scratch'"
say "INFO  scratch after append: $(tr '\n' '|' < "$MNT/scratch")"
head -c 16384 /dev/urandom > "$OUT/rand16k"
check "dd 16 KiB into scratch" dd if="$OUT/rand16k" of="$MNT/scratch" bs=4096 2>/dev/null
check "16 KiB scratch round trip" cmp "$OUT/rand16k" "$MNT/scratch"
STATE_CMD='md5sum < "$MNT/scratch"' expect_errno "write at scratch capacity" ENOSPC "No space left on device" pwrite "$MNT/scratch" 16384 4096
check "write to sink" bash -c "head -c 100000 /dev/zero > '$MNT/sink'"

say "== rejected writes leave state unchanged"
echo 1 > "$MNT/gpio/led"
for badv in "11" "x" "10" $'1\n\n'; do
  STATE_CMD='cat "$MNT/gpio/led"' expect_errno "rejected led write '${badv//$'\n'/\\n}'" EIO "Invalid argument" open "$MNT/gpio/led" wronly,trunc "$badv"
done
check "empty rewrite of led is accepted (open O_TRUNC, no data)" bash -c "printf '' > '$MNT/gpio/led'"
eq "led still 1 after rejected writes" "$(cat "$MNT/gpio/led")" "1"
echo 0 > "$MNT/gpio/led"
head -c 100 /dev/urandom > "$OUT/r100"; cat "$OUT/r100" > "$MNT/scratch"
before=$(md5sum < "$MNT/scratch")
dd if=/dev/zero of="$MNT/scratch" bs=1 count=4 seek=16384 conv=notrunc 2>/dev/null
eq "scratch unchanged after write at capacity" "$(md5sum < "$MNT/scratch")" "$before"
echo x > "$MNT/version" 2>/dev/null
eq "version unchanged after refused write" "$(cat "$MNT/version")" "embedded-9p synth 0"

say "== directories"
eq "cd gpio; ls .." "$(cd "$MNT/gpio" && ls .. | tr '\n' ' ')" "gpio pattern private scratch secret sink status version "
eq "pwd in gpio" "$(cd "$MNT/gpio" && pwd -P)" "$MNT/gpio"
eq "cd ../gpio/.." "$(cd "$MNT/gpio/../gpio/.." && pwd -P)" "$MNT"
eq "cd .. above mount root" "$(cd "$MNT" && cd .. && pwd -P)" "$(dirname "$MNT")"
eq "path with .. in the middle" "$(cat "$MNT/gpio/../version")" "embedded-9p synth 0"
expect_errno "cd into a file" ENOTDIR - chdir "$MNT/version"
expect_errno "stat missing file" ENOENT - stat "$MNT/nothere"

say "== permissions (as $(id -un))"
# Errnos below are the ones measured in docs/results/functional-*.txt. For an
# ordinary user the kernel may refuse before the server is asked, so no Rerror
# is demanded ("-"); the state and survival checks still apply.
STATE_CMD='cat "$MNT/version"' expect_errno "write to read-only file"  EACCES - open "$MNT/version" wronly,creat,trunc
expect_errno "read 0600 file"           EACCES - read "$MNT/secret"
expect_errno "list unsearchable dir"    EACCES - opendir "$MNT/private"
expect_errno "read file in 0700 dir"    EACCES - read "$MNT/private/inside"
expect_errno "read a write-only file"   EACCES - read "$MNT/sink"
expect_errno "touch new file (create)"  EACCES - open "$MNT/newfile" wronly,creat
expect_errno "mkdir"                    EACCES - mkdir "$MNT/newdir"
STATE_CMD='md5sum < "$MNT/scratch"' expect_errno "rm" EACCES - unlink "$MNT/scratch"
STATE_CMD='stat -c %a "$MNT/scratch"' expect_errno "chmod" EPERM - chmod "$MNT/scratch" 600
say "== permissions (as root: kernel allows, the SERVER must refuse)"
# Here the refusal can only come from the server: demand its Rerror text.
PROBE_PREFIX=sudo expect_errno "root reads 0600 file"     EACCES "permission denied" read "$MNT/secret"
PROBE_PREFIX=sudo expect_errno "root lists unsearchable"  EACCES "permission denied" opendir "$MNT/private"
STATE_CMD='cat "$MNT/version"' PROBE_PREFIX=sudo expect_errno "root writes read-only" EACCES "permission denied" open "$MNT/version" wronly,creat,trunc

say "== fsync"
check "fsync on scratch (python os.fsync)" python3 -c "
import os
fd=os.open('$MNT/scratch', os.O_RDWR|os.O_TRUNC); os.write(fd,b'sync\n'); os.fsync(fd); os.close(fd)"
check "dd conv=fsync" dd if=/dev/zero of="$MNT/scratch" bs=512 count=2 conv=fsync 2>/dev/null
r=$(python3 -c "
import os
fd=os.open('$MNT/gpio', os.O_RDONLY); os.fsync(fd); os.close(fd)" 2>&1 | tail -1)
say "INFO  fsync on a directory: ${r:-ok} (EINVAL comes from the kernel: v9fs directories have no fsync op)"

say "== repeated and concurrent access"
bad_loops=0
for i in $(seq 300); do [ "$(cat "$MNT/version")" = "embedded-9p synth 0" ] || bad_loops=$((bad_loops+1)); done
eq "300 sequential cats" "$bad_loops" "0"
for i in $(seq 100); do ls -l "$MNT" >/dev/null 2>&1 || bad_loops=$((bad_loops+1)); done
eq "100 sequential ls -l" "$bad_loops" "0"
pids=(); : > "$OUT/conc.err"
for w in $(seq 8); do
  ( for i in $(seq 100); do
      [ "$(cat "$MNT/version")" = "embedded-9p synth 0" ] || echo "w$w cat $i" >> "$OUT/conc.err"
      { echo $((i%2)) > "$MNT/gpio/led"; } 2>>"$OUT/conc.err"
      cat "$MNT/gpio/led" >/dev/null 2>>"$OUT/conc.err"
      ls "$MNT/gpio" >/dev/null 2>>"$OUT/conc.err"
    done ) & pids+=($!)
done
for p in "${pids[@]}"; do wait "$p"; done
eq "8 parallel workers x 100 rounds, no errors" "$(wc -c < "$OUT/conc.err")" "0"
pids=()
for w in $(seq 4); do ( cat "$MNT/pattern" | md5sum > "$OUT/par$w.md5" ) & pids+=($!); done
for p in "${pids[@]}"; do wait "$p"; done
eq "4 parallel 1 MiB reads agree" "$(cat "$OUT"/par?.md5 | sort -u | wc -l)" "1"
eq "parallel read content is right" "$(cut -d' ' -f1 "$OUT/par1.md5")" "$exp"

say "== FID peak"
python3 - <<PYEOF >> "$OUT/results.txt" 2>&1
import os
fds = []
names = ['version', 'status', 'gpio/led', 'gpio/button', 'scratch', 'pattern']
print("INFO  status before: " + open('$MNT/status').read().strip())
try:
    for i in range(60):
        fds.append(os.open('$MNT/' + names[i % len(names)], os.O_RDONLY))
    print("INFO  opened 60 descriptors at once")
except OSError as e:
    print("INFO  descriptor #%d failed: %s" % (len(fds) + 1, e))
try:
    print("INFO  status while holding %d fds: %s" % (len(fds), open('$MNT/status').read().strip()))
except OSError as e:
    print("INFO  status unreadable while the fid table is full: %s" % e)
for fd in fds:
    os.close(fd)
print("INFO  status after closing:    " + open('$MNT/status').read().strip())
PYEOF
check "mount still healthy after fid pressure" cat "$MNT/version"

say "== tail"
printf 'a\nb\nc\n' > "$MNT/scratch"
for c in "tail $MNT/version" "tail -n 1 $MNT/version" "tail -c 5 $MNT/version" "tail $MNT/status" "tail -n 1 $MNT/scratch" "tail -n 2 $MNT/scratch" "tail -c 3 $MNT/scratch" "tail -n +2 $MNT/scratch" "tail -c +1 $MNT/version"; do
  r=$(timeout 10 $c 2>&1 | tr '\n' '|'); say "INFO  $c -> '$r'"
done
r=$(timeout 3 tail -f "$MNT/version" 2>&1 | tr '\n' '|'); say "INFO  tail -f version (3 s) -> '$r'"
r=$(timeout 3 tail -F "$MNT/status" 2>&1 | tr '\n' '|'); say "INFO  tail -F status (3 s) -> '$r'"

say "INFO  final status: $(cat "$MNT/status")"
say "== umount / remount x20"
check "umount" do_umount
eq "no longer mounted" "$(grep -c " $MNT 9p " /proc/mounts)" "0"
n=0; for i in $(seq 20); do do_mount 2>/dev/null && [ "$(cat "$MNT/version")" = "embedded-9p synth 0" ] && n=$((n+1)); do_umount 2>/dev/null; done
eq "20 mount/read/umount cycles" "$n" "20"

fi
if [ "$PHASE" = length ]; then
# With LEN_ON=0 (no length callback) nothing is judged: results are recorded.
jeq() { if [ $LEN_ON = 1 ]; then eq "$@"; else say "INFO  [no-length] $1: got '$2' (would want '$3')"; fi; }
say "== reported sizes"
jeq "stat size version" "$(stat -c %s "$MNT/version")" 20
jeq "stat size status"  "$(stat -c %s "$MNT/status")" 62
jeq "stat size pattern" "$(stat -c %s "$MNT/pattern")" 1048576
jeq "stat size led"     "$(stat -c %s "$MNT/gpio/led")" 2
jeq "stat size sink"    "$(stat -c %s "$MNT/sink")" 0
jeq "stat size of a directory" "$(stat -c %s "$MNT/gpio")" 0
jeq "ls -l shows the size of version" "$(ls -l "$MNT/version" | awk '{print $5}')" 20
exp=$(python3 -c '
import sys
sys.stdout.buffer.write(bytes(((o*31) ^ (o>>8) ^ (o>>16)) & 0xff for o in range(1<<20)))' | md5sum | cut -d' ' -f1)
eq "cat pattern md5 with real size" "$(cat "$MNT/pattern" | md5sum | cut -d' ' -f1)" "$exp"
eq "cat version with real size" "$(cat "$MNT/version")" "embedded-9p synth 0"
eq "wc -c version" "$(wc -c < "$MNT/version")" 20
eq "head -c 5 version" "$(head -c 5 "$MNT/version")" "embed"

say "== copy tools"
cp "$MNT/pattern" "$OUT/cp.pattern" && eq "cp pattern md5" "$(md5sum < "$OUT/cp.pattern" | cut -d' ' -f1)" "$exp" || bad "cp pattern"
cp "$MNT/version" "$OUT/cp.version" && eq "cp version" "$(cat "$OUT/cp.version")" "embedded-9p synth 0" || bad "cp version"
cp "$MNT/status" "$OUT/cp.status" && eq "cp status is 62 bytes" "$(wc -c < "$OUT/cp.status")" 62 || bad "cp status"
dd if="$MNT/pattern" of="$OUT/dd.pattern" bs=4096 2>/dev/null; eq "dd pattern md5" "$(md5sum < "$OUT/dd.pattern" | cut -d' ' -f1)" "$exp"
r=$(python3 -c "
import mmap,os
fd=os.open('$MNT/version',os.O_RDONLY); m=mmap.mmap(fd,0,prot=mmap.PROT_READ); print(m[:5])" 2>&1 | tail -1)
say "INFO  mmap of a file (cache=none): $r"

say "== finite mutable content: scratch"
printf 'hi\n' > "$MNT/scratch"
jeq "size after write" "$(stat -c %s "$MNT/scratch")" 3
echo more >> "$MNT/scratch"
say "INFO  after one append: $(tr '\n' '|' < "$MNT/scratch") (size $(stat -c %s "$MNT/scratch"))"
jeq "append lands at the end" "$(tr '\n' '|' < "$MNT/scratch")" "hi|more|"
for i in 1 2 3 4 5 6 7 8 9 10; do echo "line$i" >> "$MNT/scratch"; done
jeq "11 appends give 12 lines" "$(wc -l < "$MNT/scratch")" 12
jeq "size follows appends" "$(stat -c %s "$MNT/scratch")" "$(wc -c < "$MNT/scratch")"
: > "$MNT/scratch"
jeq "size after ': >'" "$(stat -c %s "$MNT/scratch")" 0
echo abcdef > "$MNT/scratch"
truncate -s 3 "$MNT/scratch" 2>/dev/null
say "INFO  truncate -s 3 of 'abcdef': content '$(tr '\n\0' '|~' < "$MNT/scratch")' size $(stat -c %s "$MNT/scratch")"
jeq "truncate shrinks" "$(stat -c %s "$MNT/scratch")" 3
truncate -s 6 "$MNT/scratch" 2>/dev/null
jeq "truncate extends (zero filled)" "$(head -c 6 "$MNT/scratch" | od -An -tx1 | tr -d ' \n')" "616263000000"
printf 'a\nb\nc\nd\n' > "$MNT/scratch"
jeq "tail -n 2" "$(tail -n 2 "$MNT/scratch" | tr '\n' '|')" "c|d|"
jeq "tail -c 4" "$(tail -c 4 "$MNT/scratch" | tr '\n' '|')" "c|d|"
jeq "tail -n +3" "$(tail -n +3 "$MNT/scratch" | tr '\n' '|')" "c|d|"

say "== tail -f on growing content (scratch, appended through the mount)"
printf 'start\n' > "$MNT/scratch"
timeout 7 tail -f "$MNT/scratch" > "$OUT/tailf.scratch" 2>&1 &
tp=$!
sleep 1.5
for i in 1 2 3 4 5; do echo "add$i" >> "$MNT/scratch"; sleep 0.6; done
wait "$tp" 2>/dev/null
say "INFO  tail -f scratch output: $(tr '\n' '|' < "$OUT/tailf.scratch")"
jeq "tail -f shows start + 5 appends once each" "$(tr '\n' ' ' < "$OUT/tailf.scratch")" "start add1 add2 add3 add4 add5 "

say "== tail -f on instantaneous state (same width, changes)"
before=$(cat "$MNT/gpio/button")
timeout 7 tail -f "$MNT/gpio/button" > "$OUT/tailf.button" 2>&1 &
tp=$!
sleep 1.5; kill -USR1 "$SPID"; sleep 1.5; kill -USR1 "$SPID"; sleep 1.5; kill -USR1 "$SPID"
wait "$tp" 2>/dev/null
say "INFO  button before: $before, after 3 toggles: $(cat "$MNT/gpio/button")"
say "INFO  tail -f button output: $(tr '\n' '|' < "$OUT/tailf.button")  (the file changed three times)"
eq "cat sees each state change at once (cache=none)" "$(cat "$MNT/gpio/button")" "$([ "$before" = 0 ] && echo 1 || echo 0)"
timeout 5 tail -f "$MNT/status" > "$OUT/tailf.status" 2>&1
say "INFO  tail -f status (5 s): $(tr '\n' '|' < "$OUT/tailf.status")"
timeout 4 tail -f "$MNT/version" > "$OUT/tailf.version" 2>&1
say "INFO  tail -f version (4 s): $(tr '\n' '|' < "$OUT/tailf.version")"
say "INFO  final status: $(cat "$MNT/status")"
fi

if [ "$PHASE" = m002 ]; then
# Post-M001/M002 validation (docs/linux-mount-m002.md). NOT yet run: needs 00i's
# authorization for mount/umount. Start the server with a short setup window:
#   SERVER_ARGS="--conns 4 --waiting 1 --grace-ms 3000 --setup-ms 3000"
SETUP_MS=$(sed -n 's/.*setup=\([0-9]*\)ms.*/\1/p' "$OUT/server.log" | head -n 1)
say "INFO  server setup window: ${SETUP_MS:-unknown} ms"
case ${SETUP_MS:-0} in ''|0|[1-9]|[1-9][0-9]|[1-9][0-9][0-9]) say "ABORT: phase m002 needs --setup-ms >= 1000"; exit 1;; esac
WAIT_S=$(( SETUP_MS / 1000 + 3 ))

say "== B03: established mount idles beyond the setup window"
check "version reads before idling" test "$(cat "$MNT/version")" = "embedded-9p synth 0"
sleep "$WAIT_S"
eq "mount still works after ${WAIT_S}s idle (window ${SETUP_MS} ms)" "$(timeout 10 cat "$MNT/version")" "embedded-9p synth 0"
eq "no setup deadline fired for the mount" "$(grep -c 'setup deadline expired' "$LOG")" "0"

say "== B03: a silent TCP client is reaped; the mount is unaffected"
exec 7<>"/dev/tcp/127.0.0.1/$PORT" || bad "open silent connection"
t0=$(date +%s%3N)
timeout $(( WAIT_S + 5 )) cat <&7 >/dev/null; rc=$?
t1=$(date +%s%3N)
exec 7<&- 7>&-
eq "server closed the silent connection (cat saw EOF, not a timeout)" "$rc" "0"
elapsed=$(( t1 - t0 ))
say "INFO  silent connection closed after $elapsed ms (window $SETUP_MS ms)"
if [ "$elapsed" -ge $(( SETUP_MS - 200 )) ] && [ "$elapsed" -le $(( SETUP_MS + 1500 )) ]; then ok "closed at the deadline (+/- tolerance)"; else bad "closed at the deadline" "$elapsed ms vs $SETUP_MS"; fi
eq "exactly one setup deadline in the server log" "$(grep -c 'setup deadline expired' "$LOG")" "1"
eq "mount unaffected by the reaped client" "$(cat "$MNT/version")" "embedded-9p synth 0"

say "== M001-R: listing, redirection, short rewrite, append, truncate (with lengths)"
eq "ls root" "$(ls "$MNT" | tr '\n' ' ')" "gpio pattern private scratch secret sink status version "
check "echo 1 > led" bash -c "echo 1 > '$MNT/gpio/led'"
eq "led reads 1" "$(cat "$MNT/gpio/led")" "1"
check "echo 0 > led" bash -c "echo 0 > '$MNT/gpio/led'"
printf 'abcdef\n' > "$MNT/scratch"
eq "scratch size after write" "$(stat -c %s "$MNT/scratch")" "7"
printf 'hi\n' > "$MNT/scratch"
eq "short rewrite: content" "$(cat "$MNT/scratch")" "hi"
eq "short rewrite: size (no stale tail)" "$(stat -c %s "$MNT/scratch")" "3"
echo more >> "$MNT/scratch"
eq "append: content" "$(tr '\n' '|' < "$MNT/scratch")" "hi|more|"
eq "append: size" "$(stat -c %s "$MNT/scratch")" "8"
truncate -s 3 "$MNT/scratch"
eq "truncate -s 3: content" "$(tr '\n' '|' < "$MNT/scratch")" "hi|"
eq "truncate -s 3: size" "$(stat -c %s "$MNT/scratch")" "3"
truncate -s 6 "$MNT/scratch"
eq "truncate -s 6 zero-fills" "$(od -An -tx1 < "$MNT/scratch" | tr -d ' \n')" "68690a000000"
eq "truncate -s 6: size" "$(stat -c %s "$MNT/scratch")" "6"
: > "$MNT/scratch"
eq "': >' size" "$(stat -c %s "$MNT/scratch")" "0"
printf 'keep\n' > "$MNT/scratch"
# Provider obligation: a refused truncate changes neither content nor length.
# The kernel's errno for the server's "No space left on device" is OBSERVED.
STATE_CMD='printf "%s|" "$(cat "$MNT/scratch")" "$(stat -c %s "$MNT/scratch")"' observe_errno "truncate beyond capacity is refused" "No space left on device" truncate "$MNT/scratch" 20000
eq "scratch kept after refused truncate: content" "$(cat "$MNT/scratch")" "keep"
eq "scratch kept after refused truncate: size" "$(stat -c %s "$MNT/scratch")" "5"

say "== M001-R: name with an invalid UTF-8 byte (errno OBSERVED, not assumed)"
observe_errno "stat of a name with byte 0xFF" "-" stat "$MNT/bad"$'\xff'
observe_errno "open of a name with byte 0xFF" "-" open "$MNT/bad"$'\xff' rdonly
eq "mount works after invalid names" "$(cat "$MNT/version")" "embedded-9p synth 0"
say "INFO  Rerror texts the server logged for those names: $(grep -o 'Rerror "[^"]*"' "$LOG" | sort | uniq -c | tr '\n' ';')"
fi

if [ "$PHASE" = recovery ]; then
say "== disconnect and recovery"
grep -q " $MNT 9p " /proc/mounts && do_umount
now_ms() { date +%s%3N; }

say "-- A. server SIGKILL under a live mount (peer closed: FIN/RST)"
do_mount; require_mounted
exec 9< "$MNT/scratch"
t0=$(now_ms); kill -9 "$SPID"; wait "$SPID" 2>/dev/null; SPID=""
r=$(timeout 30 ls "$MNT" 2>&1); rc=$?; t1=$(now_ms)
say "INFO  ls after SIGKILL: rc=$rc after $((t1-t0)) ms: '${r//$'\n'/ | }'"
r=$(timeout 30 cat "$MNT/version" 2>&1); say "INFO  cat after SIGKILL: rc=$? '${r//$'\n'/ | }'"
exec 9<&-
t0=$(now_ms)
if timeout 20 sudo umount "$MNT" 2>/dev/null; then say "INFO  plain umount worked after $(( $(now_ms)-t0 )) ms"
else say "INFO  plain umount failed/hung; using umount -f -l"; sudo umount -f -l "$MNT"; fi
eq "stale mount removed" "$(grep -c " $MNT 9p " /proc/mounts)" "0"
start_server && ok "server restarted" || bad "server restarted"
check "remount after server crash" do_mount
eq "read works after remount" "$(cat "$MNT/version")" "embedded-9p synth 0"
do_umount

say "-- B. server frozen (SIGSTOP): TCP connection stays up, nothing answers"
do_mount; require_mounted
kill -STOP "$SPID"
rm -f "$OUT/b.rc"
t0=$(now_ms)
( cat "$MNT/version" > "$OUT/b.out" 2>&1; echo $? > "$OUT/b.rc"; now_ms > "$OUT/b.t" ) &
bpid=$!
sleep 8
if [ -e "$OUT/b.rc" ]; then say "INFO  cat finished while the server was frozen (rc=$(cat "$OUT/b.rc"))"
else say "INFO  cat still blocked after 8 s with the server frozen (no client-side timeout)"; fi
cpid=$(pgrep -n -f "^cat $MNT/version"); state=$(ps -o stat= -p "${cpid:-0}" 2>/dev/null)
say "INFO  blocked cat: pid=${cpid:-none} state=${state:-gone}"
[ -n "$cpid" ] && kill -TERM "$cpid" 2>/dev/null; sleep 3
if kill -0 "${cpid:-0}" 2>/dev/null; then say "INFO  SIGTERM does not remove the blocked cat after 3 s"; else say "INFO  SIGTERM removed the blocked cat"; fi
t1=$(now_ms); kill -CONT "$SPID"
for _ in $(seq 100); do [ -e "$OUT/b.rc" ] && break; sleep 0.1; done
wait "$bpid" 2>/dev/null
say "INFO  after SIGCONT the request finished in $(( $(cat "$OUT/b.t" 2>/dev/null || now_ms) - t1 )) ms, rc=$(cat "$OUT/b.rc" 2>/dev/null)"
eq "mount usable again after the server resumes" "$(timeout 20 cat "$MNT/version")" "embedded-9p synth 0"
do_umount

say "-- C. server frozen, then killed: how fast do waiting clients learn it?"
do_mount; require_mounted
kill -STOP "$SPID"; rm -f "$OUT/c.rc"
( cat "$MNT/version" > "$OUT/c.out" 2>&1; echo $? > "$OUT/c.rc"; now_ms > "$OUT/c.t" ) &
cbg=$!
sleep 3
t0=$(now_ms); kill -9 "$SPID"; wait "$SPID" 2>/dev/null; SPID=""
for _ in $(seq 100); do [ -e "$OUT/c.rc" ] && break; sleep 0.1; done
wait "$cbg" 2>/dev/null
say "INFO  blocked request failed $(( $(cat "$OUT/c.t" 2>/dev/null || now_ms) - t0 )) ms after the server died, rc=$(cat "$OUT/c.rc" 2>/dev/null): $(tr '\n' ' ' < "$OUT/c.out")"
timeout 20 sudo umount "$MNT" 2>/dev/null || sudo umount -f -l "$MNT"
eq "stale mount removed" "$(grep -c " $MNT 9p " /proc/mounts)" "0"
start_server && ok "server restarted" || bad "server restarted"

say "-- D. client leaves with fids open: the server must reclaim them"
do_mount; require_mounted; exec 9< "$MNT/scratch"; exec 8< "$MNT/version"
sudo umount -f -l "$MNT"; exec 9<&- 8<&-
sleep 1
say "INFO  server log tail: $(tail -n 3 "$OUT/server.log" | tr '\n' '|')"
eq "server closed the abandoned connection (last event)" "$(sed -E 's/^\[[0-9.]+\] //' "$OUT/server.log" | grep -E '^(admit|close) ' | tail -n 1 | cut -c1-5)" "close"

say "-- E. orderly shutdown (SIGTERM) with an open fid"
do_mount; require_mounted; exec 9< "$MNT/scratch"
kill -TERM "$SPID"; wait "$SPID" 2>/dev/null; SPID=""
exec 9<&-; sudo umount -f -l "$MNT" 2>/dev/null
grep -E "stopping|after shutdown" "$OUT/server.log" | tail -2 | sed 's/^/INFO  /' | tee -a "$OUT/results.txt"
fi
say
say "RESULT: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
