#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Admission policy against the real Linux client (docs/transport.md section 3).
# With --conns 1 a second mount opens a second TCP connection. REJECT_NEW +
# grace must keep the first mount working and refuse the second one after the
# grace period. Needs sudo for mount/umount only. Uses a second mount point.
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
say() { printf '%s\n' "$*"; }
. "$ROOT/tests/lib_env.sh"
PORT=${PORT:-5640}
M1=${M1:-/mnt/e9p}
M2=${M2:-/mnt/e9p2}
OUT=${OUT:-$ROOT/build/mount-admission}
BIN=$ROOT/build/plain/e9p_synth_server
mkdir -p "$OUT"
SPID=""
now_ms() { date +%s%3N; }
cleanup() {
  for m in "$M2" "$M1"; do
    grep -q " $m 9p " /proc/mounts && { timeout 15 sudo umount "$m" 2>/dev/null || sudo umount -f -l "$m" 2>/dev/null; }
  done
  [ -n "$SPID" ] && { kill "$SPID" 2>/dev/null; wait "$SPID" 2>/dev/null; }
}
trap cleanup EXIT
trap 'exit 130' INT TERM
for m in "$M1" "$M2"; do
  grep -q " $m " /proc/mounts && { echo "$m is already mounted"; exit 1; }
  [ -d "$m" ] && [ -n "$(ls -A "$m" 2>/dev/null)" ] && { echo "$m is not empty"; exit 1; }
done
ss -ltn | grep -q ":$PORT " && { echo "port $PORT in use"; exit 1; }
make -C "$ROOT" BUILD=build/plain CFLAGS="-O2 -g" server >/dev/null || exit 1
say "== environment"
record_env
say "msize:  client_requested_msize=4096 server_max_msize=4096 (negotiated_msize: see the mount line below)"
say "server: $BIN --port $PORT --msize 4096 --conns 1 --waiting 1 --grace-ms 3000 -v"
sudo modprobe 9pnet_fd && sudo modprobe 9p || exit 1
sudo mkdir -p "$M1" "$M2"
"$BIN" --port "$PORT" --msize 4096 --conns 1 --waiting 1 --grace-ms 3000 -v 2> "$OUT/server.log" &
SPID=$!
sleep 0.5
O="trans=tcp,port=$PORT,version=9p2000,cache=none,msize=4096"
sudo timeout 30 mount -t 9p 127.0.0.1 "$M1" -o "$O" || { echo "FAIL first mount"; exit 1; }
grep -q " $M1 9p " /proc/mounts || exit 1
say "effective mount line: $(grep " $M1 9p " /proc/mounts)"
echo "first mount ok: $(cat "$M1/version")"
t0=$(now_ms)
sudo timeout 30 mount -t 9p 127.0.0.1 "$M2" -o "$O" 2> "$OUT/second.err"; rc=$?
t1=$(now_ms)
echo "second mount: rc=$rc after $((t1-t0)) ms: $(tr '\n' ' ' < "$OUT/second.err")"
echo "first mount still works: $(cat "$M1/version")"
grep -E "refuse|admit" "$OUT/server.log" | sed 's/^/server: /'
[ "$rc" -ne 0 ] && [ "$(cat "$M1/version")" = "embedded-9p synth 0" ]
