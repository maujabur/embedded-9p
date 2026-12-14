#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Silent network loss, measured with the real Linux 9p client (issue #2, P3).
#
# Isolation: two throw-away network namespaces joined by a veth pair; the
# server runs in one, `mount` runs in the other (the kernel client opens its
# TCP socket in the network namespace of the process that mounts). Packet loss
# is injected with `tc netem` on the veth ends INSIDE those namespaces. The
# host's own interfaces, routes, firewall and sysctls are never touched, and
# nothing persists: the namespaces vanish on `ip netns del` (and on reboot).
#
# Needs sudo for: ip netns, ip link, tc, mount, umount, modprobe. Run it only
# with the owner's approval. Scenarios (see docs/linux-mount.md):
#   S1  client vanished, connection truly idle (Send-Q 0) -> server keepalive
#   S2  client vanished, reply left unacked -> retransmission; with and without
#       TCP_USER_TIMEOUT (the run without it can take ~15 min: CAP_LONG)
#   S3  network lost for 10 s / 60 s with a request in flight, then healed
#   S4  idle connection, outage, heal
#   S5  server frozen (SIGSTOP), TCP up
#   S6  network lost for good with a client request in flight: client side
#       (CAP_LONG)
#
#   tests/netns_silent_loss.sh [-s "S1 S2 ..."]   env: CAP (s), OUTAGES, FREEZE_S
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PORT=${PORT:-5640}; MNT=${MNT:-/mnt/e9p}
OUT=${OUT:-$ROOT/build/netns-run}
BIN=$ROOT/build/plain/e9p_synth_server
NS_C=e9p-cli; NS_S=e9p-srv; IF_C=e9p-c; IF_S=e9p-s
IP_C=10.99.0.1; IP_S=10.99.0.2
CAP=${CAP:-100}            # seconds to wait for a detection before giving up
CAP_LONG=${CAP_LONG:-1200} # for cases governed by tcp_retries2
OUTAGES=${OUTAGES:-"10 60"}
FREEZE_S=${FREEZE_S:-60}
SCEN="S1 S2 S3 S4 S5 S6"
while getopts "s:" o; do case $o in s) SCEN=$OPTARG;; *) exit 2;; esac; done

mkdir -p "$OUT"; : > "$OUT/results.txt"
say() { printf '%s\n' "$*" | tee -a "$OUT/results.txt"; }
. "$ROOT/tests/lib_env.sh"
SUDO=${SUDO:-sudo}
. "$ROOT/tests/lib_mount_owner.sh"
say "== environment"
record_env
say "server: $BIN (arguments per scenario, see the log); netem/tc: $(tc -V 2>&1 | head -n 1); ip: $(ip -V 2>&1 | head -n 1)"
now_ms() { date +%s%3N; }
NS_MADE=0

loss_off() {
  sudo ip netns exec $NS_C tc qdisc del dev $IF_C root 2>/dev/null
  sudo ip netns exec $NS_S tc qdisc del dev $IF_S root 2>/dev/null
  return 0
}
# loss_on both|cli|srv   cli = drop what the client sends, srv = drop what the server sends
loss_on() {
  case $1 in both|cli) sudo ip netns exec $NS_C tc qdisc replace dev $IF_C root netem loss 100% ;; esac
  case $1 in both|srv) sudo ip netns exec $NS_S tc qdisc replace dev $IF_S root netem loss 100% ;; esac
}
srv_pid() { cat "$OUT/srv.pid" 2>/dev/null; }
WRAP=""
# sudo suspends itself when its child is stopped; resume the wrappers too
cont_all() { local p; p=$(srv_pid); [ -n "$p" ] && kill -CONT "$p" 2>/dev/null
             [ -n "$WRAP" ] && sudo kill -CONT -- "-$WRAP" 2>/dev/null; return 0; }
# one-line TCP state of the 9P connection, seen from a namespace
sock() { # $1 = netns
  sudo ip netns exec "$1" ss -tnoi state established "( sport = :$PORT or dport = :$PORT )" 2>/dev/null |
    awk 'NR>1' | tr -s ' \t\n' ' ' | grep -oE '^[0-9]+ [0-9]+ |timer:\([^)]*\)|backoff:[0-9]+|unacked:[0-9]+|retrans:[0-9/]+' | tr '\n' ' '
}
log_sock() { say "TCP   $1: server[Recv-Q Send-Q ...]=$(sock $NS_S)| client=$(sock $NS_C)"; }
# wait until the server's Send-Q is 0, i.e. nothing is in flight
wait_quiet() { for _ in $(seq 50); do [ "$(sock $NS_S | awk '{print $2}')" = 0 ] && return 0; sleep 0.1; done; return 1; }
start_server() { # args: extra server options
  rm -f "$OUT/srv.pid"
  [ -s "$OUT/server.log" ] && { echo "---- next server"; } >> "$OUT/server.log"
  cat "$OUT/server.log" >> "$OUT/server-all.log" 2>/dev/null; : > "$OUT/server.log"
  # setsid: own session and process group. Without it, SIGSTOP on the server
  # makes the intermediate sudo suspend its whole process group, this script
  # included (observed in the first run).
  setsid sudo ip netns exec $NS_S sudo -u "$(id -un)" bash -c \
    "echo \$\$ > '$OUT/srv.pid'; exec '$BIN' --bind $IP_S --port $PORT --msize 4096 --conns 1 --waiting 1 -v $* 2> '$OUT/server.log'" &
  WRAP=$!   # session/process-group leader of the sudo wrappers
  for _ in $(seq 50); do grep -q listening "$OUT/server.log" 2>/dev/null && return 0; sleep 0.1; done
  return 1
}
stop_server() {
  local p; p=$(srv_pid)
  cont_all
  [ -n "$p" ] && { kill "$p" 2>/dev/null
                   for _ in $(seq 30); do kill -0 "$p" 2>/dev/null || break; sleep 0.1; done
                   kill -9 "$p" 2>/dev/null; }
  rm -f "$OUT/srv.pid"
  [ -n "$WRAP" ] && { sudo kill -CONT -- "-$WRAP" 2>/dev/null; for _ in $(seq 30); do kill -0 "$WRAP" 2>/dev/null || break; sleep 0.1; done; }
  WRAP=""
}
do_mount() {
  # nsenter --net joins ONLY the network namespace. `ip netns exec` would also
  # create a private mount namespace and the mount would never reach the host.
  # Ownership: the mount is registered (identity from mountinfo) only after it
  # succeeded, and only that identity is ever unmounted (lib_mount_owner.sh).
  acquire_mount "$MNT" sudo nsenter --net=/run/netns/$NS_C timeout 30 mount -t 9p $IP_S "$MNT" \
    -o "trans=tcp,port=$PORT,version=9p2000,cache=none,msize=4096"
}
do_umount() { # normal first, forced/lazy only to recover, both on OUR mount only
  release_mount "$MNT"; local rc=$?
  [ "$rc" = 1 ] && { force_release_mount "$MNT"; rc=$?; }
  return "$rc"
}
# Installed only after the namespaces below exist: until then there is nothing
# of ours to clean, and the namespace/tc/umount steps must never reach objects
# of the same name that belong to somebody else.
cleanup() {
  [ "$NS_MADE" = 1 ] && loss_off
  cleanup_mounts
  stop_server
  cat "$OUT/server.log" >> "$OUT/server-all.log" 2>/dev/null
  if [ "$NS_MADE" = 1 ]; then sudo ip netns del $NS_C 2>/dev/null; sudo ip netns del $NS_S 2>/dev/null; fi
}

# --- preconditions
ip netns list | grep -qE "^($NS_C|$NS_S)\b" && { echo "namespace $NS_C/$NS_S already exists"; exit 1; }
mount_busy "$MNT" && { echo "ABORT: $MNT is a mount point (not ours): nothing touched"; exit 1; }
[ -d "$MNT" ] && [ -n "$(ls -A "$MNT" 2>/dev/null)" ] && { echo "$MNT not empty"; exit 1; }
make -C "$ROOT" BUILD=build/plain CFLAGS="-O2 -g" server >/dev/null || exit 1
sudo modprobe 9pnet_fd || exit 1
sudo modprobe 9p || exit 1
[ -d "$MNT" ] || sudo mkdir "$MNT" || exit 1

# --- topology: from the first successful "ip netns add" the trap exists, and
# each namespace is deleted only if THIS run created it.
sudo ip netns add $NS_C || exit 1
NS_MADE=1
trap cleanup EXIT
trap 'exit 130' INT TERM
sudo ip netns add $NS_S || exit 1
sudo ip link add $IF_C type veth peer name $IF_S || exit 1
sudo ip link set $IF_C netns $NS_C && sudo ip link set $IF_S netns $NS_S || exit 1
sudo ip -n $NS_C addr add $IP_C/24 dev $IF_C; sudo ip -n $NS_C link set $IF_C up; sudo ip -n $NS_C link set lo up
sudo ip -n $NS_S addr add $IP_S/24 dev $IF_S; sudo ip -n $NS_S link set $IF_S up; sudo ip -n $NS_S link set lo up
sudo ip netns exec $NS_C ping -c1 -W2 $IP_S >/dev/null || { say "namespaces cannot reach each other"; exit 1; }
say "== environment"
say "kernel: $(uname -srvm)"
say "date:   $(date -u +%FT%TZ)   git: $(git -C "$ROOT" rev-parse --short HEAD)"
say "tcp_retries2=$(cat /proc/sys/net/ipv4/tcp_retries2) (host default; the namespaces inherit it)"
say "netns:  $NS_C ($IP_C) <-veth-> $NS_S ($IP_S), loss via tc netem; cap per wait: ${CAP}s"

# time of the first "close" line after a marker time (ms), from the server log
server_close_ms() { # $1 = after_ms
  sed -nE 's/^\[([0-9]+)\.([0-9]{3})\] close .*/\1\2/p' "$OUT/server.log" | awk -v a="$1" '$1 >= a {print $1; exit}'
}
wait_server_close() { # $1=after_ms $2=cap_s ; prints detection ms or "none"
  local end=$(( $(now_ms) + $2 * 1000 )) c
  while [ "$(now_ms)" -lt "$end" ]; do
    c=$(server_close_ms "$1"); [ -n "$c" ] && { echo $(( c - $1 )); return; }
    sleep 0.5
  done
  echo none
}
fresh() { stop_server; do_umount; loss_off; start_server "$@" && do_mount || { say "setup failed"; return 1; }; }

for sc in $SCEN; do
case $sc in
S1)
  for ka in "5,2,3" "30,5,3"; do
    say "== S1 client vanished, idle connection; server keepalive idle,interval,count = $ka"
    fresh --keepalive "$ka" || continue
    cat "$MNT/version" >/dev/null
    sleep 1; wait_quiet || say "INFO  connection not quiet before the cut"
    log_sock "S1 before cut"
    t0=$(now_ms); loss_on both
    sleep 3; log_sock "S1 3 s after cut"
    d=$(wait_server_close "$t0" "$CAP")
    log_sock "S1 at detection"
    say "INFO  S1 server log at close: $(grep ' close ' "$OUT/server.log" | tail -n 1)"
    say "RESULT S1 keepalive=$ka: server closed the connection after: ${d} ms (calculated idle+interval*count: $(( ${ka%%,*} + $(echo "$ka" | cut -d, -f2) * ${ka##*,} )) s)"
    loss_off; do_umount
  done ;;
S2)
  for ut in ${S2_UT:-0 15000}; do
    say "== S2 reply left unacked (server->client direction dropped); user-timeout=${ut} ms"
    fresh --keepalive 5,2,3 --user-timeout "$ut" || continue
    cat "$MNT/version" >/dev/null
    sleep 1; wait_quiet
    cap=$CAP; [ "$ut" = 0 ] && cap=$CAP_LONG
    rm -f "$OUT/s2.rc" "$OUT/s2.t" "$OUT/s2.out"
    loss_on srv
    t0=$(now_ms)
    ( cat "$MNT/version" > "$OUT/s2.out" 2>&1; r=$?; now_ms > "$OUT/s2.t"; echo $r > "$OUT/s2.rc" ) &
    s2p=$!
    sleep 3; log_sock "S2 ut=$ut 3 s after cut"
    d=$(wait_server_close "$t0" "$cap")
    log_sock "S2 ut=$ut at detection"
    say "RESULT S2 user-timeout=$ut: server closed the connection after: ${d} ms (cap ${cap} s)"
    say "INFO  S2 server log at close: $(grep ' close ' "$OUT/server.log" | tail -n 1)"
    say "INFO  S2 client request still pending at server close: $([ -e "$OUT/s2.rc" ] && echo "no, it failed $(( $(cat "$OUT/s2.t") - t0 )) ms after the cut, rc=$(cat "$OUT/s2.rc")" || echo yes)"
    pending=1; [ -e "$OUT/s2.rc" ] && pending=0
    th=$(now_ms); loss_off
    for _ in $(seq 600); do [ -e "$OUT/s2.rc" ] && break; sleep 0.1; done
    if [ $pending = 1 ] && [ -e "$OUT/s2.rc" ]; then
      say "RESULT S2 user-timeout=$ut: pending client request ended $(( $(cat "$OUT/s2.t") - th )) ms after the network healed, rc=$(cat "$OUT/s2.rc") '$(tr '\n' ' ' < "$OUT/s2.out")'"
    else say "INFO  S2 client request after heal: rc=$(cat "$OUT/s2.rc" 2>/dev/null || echo pending) '$(tr '\n' ' ' < "$OUT/s2.out")'"; fi
    t1=$(now_ms); r=$(timeout 30 cat "$MNT/version" 2>&1); rc=$?
    say "INFO  S2 next request on the same mount: rc=$rc in $(( $(now_ms) - t1 )) ms '$r'"
    kill "$s2p" 2>/dev/null
    t1=$(now_ms); do_umount; say "INFO  S2 umount took $(( $(now_ms) - t1 )) ms"
  done ;;
S3)
  for out in $OUTAGES; do
    say "== S3 server vanished for ${out} s while a request is in flight, then the network heals"
    fresh --keepalive 0 || continue
    cat "$MNT/version" >/dev/null
    rm -f "$OUT/s3.done"
    loss_on both
    t0=$(now_ms)
    ( cat "$MNT/version" > "$OUT/s3.out" 2>&1; echo $? > "$OUT/s3.rc"; now_ms > "$OUT/s3.tmp"; mv "$OUT/s3.tmp" "$OUT/s3.done" ) &
    s3p=$!
    sleep 3; log_sock "S3 outage=${out}s 3 s in"
    sleep $(( out - 3 )); log_sock "S3 outage=${out}s at heal"
    if [ -e "$OUT/s3.done" ]; then say "RESULT S3 outage=${out}s: request FAILED/finished during the outage after $(( $(cat "$OUT/s3.done") - t0 )) ms rc=$(cat "$OUT/s3.rc")"
    else
      th=$(now_ms); loss_off
      for _ in $(seq $((CAP*2))); do [ -e "$OUT/s3.done" ] && break; sleep 0.5; done
      if [ -e "$OUT/s3.done" ]; then
        say "RESULT S3 outage=${out}s: still blocked at heal; completed $(( $(cat "$OUT/s3.done") - th )) ms after the network healed, rc=$(cat "$OUT/s3.rc") out='$(tr '\n' ' ' < "$OUT/s3.out")'"
      else say "RESULT S3 outage=${out}s: not completed within ${CAP}s after heal"; fi
    fi
    loss_off; kill "$s3p" 2>/dev/null; do_umount
  done ;;
S4)
  say "== S4 idle mount, 20 s outage with no traffic, then heal"
  fresh --keepalive 0 || continue
  cat "$MNT/version" >/dev/null
  loss_on both; sleep 20; loss_off
  t0=$(now_ms); r=$(timeout 60 cat "$MNT/version" 2>&1); rc=$?
  say "RESULT S4: first request after the idle outage: rc=$rc in $(( $(now_ms) - t0 )) ms: '$r'"
  do_umount ;;
S5)
  say "== S5 server frozen (SIGSTOP) for ${FREEZE_S} s with TCP up and server keepalive on"
  fresh --keepalive 5,2,3 || continue
  cat "$MNT/version" >/dev/null
  p=$(srv_pid); kill -STOP "$p"
  rm -f "$OUT/s5.done"; t0=$(now_ms)
  ( cat "$MNT/version" > "$OUT/s5.out" 2>&1; echo $? > "$OUT/s5.rc"; now_ms > "$OUT/s5.tmp"; mv "$OUT/s5.tmp" "$OUT/s5.done" ) &
  sleep 3; log_sock "S5 3 s into the freeze"
  sleep $(( FREEZE_S - 3 )); log_sock "S5 at end of freeze"
  [ -e "$OUT/s5.done" ] && say "RESULT S5: request ended while frozen after $(( $(cat "$OUT/s5.done") - t0 )) ms" \
                        || say "RESULT S5: request still blocked after ${FREEZE_S} s; server-side close seen: $(server_close_ms "$t0" | grep -c .)"
  th=$(now_ms); cont_all
  for _ in $(seq 100); do [ -e "$OUT/s5.done" ] && break; sleep 0.1; done
  say "RESULT S5: completed $(( $(cat "$OUT/s5.done" 2>/dev/null || now_ms) - th )) ms after SIGCONT, rc=$(cat "$OUT/s5.rc" 2>/dev/null)"
  do_umount ;;
S6)
  say "== S6 network lost for good while a client request is in flight (client-side detection)"
  fresh --keepalive 5,2,3 || continue
  cat "$MNT/version" >/dev/null
  sleep 1; wait_quiet
  rm -f "$OUT/s6.done"
  loss_on both
  t0=$(now_ms)
  ( cat "$MNT/version" > "$OUT/s6.out" 2>&1; echo $? > "$OUT/s6.rc"; now_ms > "$OUT/s6.tmp"; mv "$OUT/s6.tmp" "$OUT/s6.done" ) &
  s6p=$!
  sleep 3; log_sock "S6 3 s after cut"
  ds=$(wait_server_close "$t0" 60)
  say "INFO  S6 server log at close: $(grep ' close ' "$OUT/server.log" | tail -n 1)"
  say "RESULT S6: server side (keepalive 5,2,3, nothing unacked on its side) closed after: ${ds} ms"
  end=$(( $(now_ms) + CAP_LONG * 1000 ))
  while [ ! -e "$OUT/s6.done" ] && [ "$(now_ms)" -lt "$end" ]; do sleep 1; done
  log_sock "S6 at client detection"
  if [ -e "$OUT/s6.done" ]; then
    say "RESULT S6: client request failed $(( $(cat "$OUT/s6.done") - t0 )) ms after the cut, rc=$(cat "$OUT/s6.rc"): $(tr '\n' ' ' < "$OUT/s6.out")"
  else say "RESULT S6: client request still blocked after ${CAP_LONG} s"; fi
  r=$(timeout 20 ls "$MNT" 2>&1); say "INFO  S6 ls afterwards: rc=$? '$r'"
  loss_off
  t1=$(now_ms); do_umount; say "INFO  S6 umount took $(( $(now_ms) - t1 )) ms"
  kill "$s6p" 2>/dev/null
  t1=$(now_ms); do_mount && cat "$MNT/version" >/dev/null && say "RESULT S6: remount + read after heal ok in $(( $(now_ms) - t1 )) ms" || say "RESULT S6: remount failed"
  do_umount ;;
esac
done
say "== done"
