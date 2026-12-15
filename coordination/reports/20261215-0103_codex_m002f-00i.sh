#!/bin/bash
# D007. Execute as the operator in tmux window 6. No password handling.
set -euo pipefail
umask 022
sha=65fa7619a1a0762ae2026511ecf674bb5c1cee83
base=$(cd "$(dirname "$0")/../../.." && pwd -P)
cd "$base/linux"
stop() { echo "PARADA. Preserve os registros e informe 005/00i." >&2; exit 1; }
[[ $(hostname) == server && $EUID != 0 ]] || stop
clean() {
    local changes
    [[ $(git rev-parse HEAD) == "$sha" ]] || stop
    changes=$(git status --porcelain --ignored)
    [[ -z $changes || $changes == '!! build/' ]] || stop
}
clean
[[ ! -e build && ! -L build ]] || stop
[[ $(stat -c %u:%a "$base") == "$EUID:700" ]] || stop
for tool in gcc make ss python3 timeout sha256sum sudo tmux; do command -v "$tool" >/dev/null; done
snapshot() {
    local p mounts
    date -u
    git rev-parse HEAD
    git status --porcelain
    mounts=$(awk '$5 ~ /^\/mnt\/e9p2?(\/|$)/ {print "mount",$0}' /proc/self/mountinfo)
    if [[ -n $mounts ]]; then printf '%s\n' "$mounts"; fi
    for p in /mnt/e9p /mnt/e9p2; do
        if [[ -n $mounts ]]; then continue; fi
        if [[ -L $p || -e $p ]]; then
            [[ ! -L $p && -d $p ]] || stop
            stat -c 'dir %n %d:%i' "$p"
        else echo "absent $p"; fi
    done
    awk '$1 ~ /^9p/ {print "module",$0}' /proc/modules
    ps -eo pid,ppid,lstart,comm | awk '$NF ~ /^(e9p_synth_serve[r]?|errno_probe|mount_smoke.sh|mount_admission)$/ {print "process",$0}'
    ss -Hltnp 'sport = :5640' | sed 's/^/listener /'
}
if [[ ${1:-} == --check ]]; then
    snapshot
    exit 0
fi
[[ $# == 0 && -t 0 && -t 1 && -t 2 && -n ${TMUX_PANE:-} ]] || stop
[[ $(tmux display-message -p -t "$TMUX_PANE" '#{window_index}') == 6 ]] || stop
for key in SUDO MOUNTINFO PROBE_PREFIX PROBE_GUARD ALLOW_DIRTY PORT MNT MNT2 OUT MSIZE SERVER_ARGS EXPECT_NEGOTIATED; do
    [[ ! -v $key ]] || stop
done
if compgen -A variable E9P_ >/dev/null; then stop; fi
r="$base/evidence"
mkdir -m 700 "$r"
echo "Registros em $r e $PWD/build"
finish() {
    local rc=$? observed
    trap - EXIT
    set +e
    (set -e; snapshot) >"$r/final"
    observed=$?
    if [[ $observed != 0 ]]; then echo "Estado final incerto"; rc=1; fi
    cat "$r/final"
    if [[ -f $r/pre.dirs ]]; then
        awk '/^(dir|absent) /' "$r/final" >"$r/final.dirs"
        diff -u "$r/pre.dirs" "$r/final.dirs" || rc=1
    fi
    awk '/^(mount|process|listener) / {exit 1}' "$r/final" || rc=1
    echo "exit=$rc" | tee "$r/exit"
    exit "$rc"
}
trap finish EXIT
inspect() {
    local file=$r/$1
    snapshot >"$file"
    cat "$file"
    awk '/^(mount|process|listener) / {exit 1}' "$file" || stop
    awk '/^(dir|absent) /' "$file" >"$file.dirs"
    if [[ $1 != pre ]]; then diff -u "$r/pre.dirs" "$file.dirs" || stop; fi
}
inspect pre
{ uname -srvm; gcc --version; } | tee "$r/tools"
make CC=gcc SAN=1 test 2>&1 | tee "$r/host.log"
tests/test_errno_oracle.sh build/errno_probe 2>&1 | tee "$r/oracle.log"
inspect ready
phase() {
    local label=$1 answer rc=0
    shift
    clean
    echo "Confira o estado. Digite $label para iniciar essa etapa ou Enter para parar."
    read -r answer
    [[ $answer == "$label" ]] || stop
    # Only stdout is copied. The operator and sudo share the controlling tty.
    "$@" | tee "$r/$label.log" || rc=$?
    echo "$rc" >"$r/$label.rc"
    inspect "$label.post"
    [[ $rc == 0 ]] || stop
    awk '/ABORT:|RESIDUE:|FAIL  |STUB MODE/ {bad=1}
         /^RESULT: [0-9]+ passed, 0 failed$/ {ok++}
         END {exit (bad || ok != 1)}' "$r/$label.log" || stop
}
phase A env EXPECT_NEGOTIATED=4096 MSIZE=8192 SERVER_ARGS="--msize 4096 --conns 1 --waiting 1" tests/mount_smoke.sh
phase B1 env MSIZE=4096 tests/mount_smoke.sh
phase B2 tests/mount_smoke.sh
phase C env MSIZE=4096 SERVER_ARGS="--msize 4096 --conns 1 --waiting 1" tests/mount_smoke.sh -p length
phase D env SERVER_ARGS="--conns 4 --waiting 1 --grace-ms 3000 --setup-ms 3000" tests/mount_smoke.sh -p m002
phase E tests/mount_admission.sh
phase F env MSIZE=4096 tests/mount_smoke.sh -p recovery
clean
echo "A–F encerradas. Conferir estado final e entregar os registros a 005."
