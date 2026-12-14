#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Unit tests of the negative-test oracle (tests/lib_errno_oracle.sh) and of
# errno_probe. Unprivileged: no mount, no sudo, no network. The oracle is
# driven with a stub probe so that every way of "failing for the wrong reason"
# (timeout, crash, wrong errno, transport errno, no server evidence, changed
# connection, dead session, changed state) is shown to be rejected.
#
#   tests/test_errno_oracle.sh [path-to-errno_probe]
# shellcheck disable=SC2089,SC2090
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
REAL_PROBE=${1:-$ROOT/build/errno_probe}
[ -x "$REAL_PROBE" ] || { echo "errno_probe not built: $REAL_PROBE"; exit 2; }
T=$(mktemp -d "${TMPDIR:-/tmp}/oracle.XXXXXX") || exit 2
trap 'rm -rf "$T"' EXIT
pass=0; fail=0; RES=""; MSG=""
ok()  { RES=ok; MSG=$1; }
bad() { RES=bad; MSG="$1 [$2]"; }
say() { :; }
. "$ROOT/tests/lib_errno_oracle.sh"

# t_pass NAME / t_fail NAME REGEX : run expect_errno args after "--"
verdict() { # want(ok|bad) name regex
  if [ "$RES" = "$1" ] && { [ -z "$3" ] || [[ "$MSG" =~ $3 ]]; }; then
    pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  $2: wanted $1 /$3/ got $RES: $MSG"; fi
}

# ---- stub probe: behavior chosen by STUB (a shell snippet) -----------------
STUBBIN=$T/stub
cat > "$STUBBIN" <<'STUB'
#!/usr/bin/env bash
eval "$STUB"
STUB
chmod +x "$STUBBIN"
PROBE=$STUBBIN
LOG=$T/server.log
: > "$LOG"
printf '[1.000] admit  127.0.0.1:1\n' >> "$LOG"
export LOG T

run() { RES=""; MSG=""; "$@" >/dev/null; }

STUB='echo "RESULT stage=open errno=ENOENT"; exit 1'; export STUB
run expect_errno "right errno" ENOENT - x;                   verdict ok  "right errno" ""
STUB='echo "RESULT stage=open errno=EACCES"; exit 1'; export STUB
run expect_errno "wrong errno" ENOENT - x;                   verdict bad "wrong errno" "got EACCES, want ENOENT"
STUB='echo "RESULT ok"'; export STUB
run expect_errno "unexpected success" ENOENT - x;            verdict bad "unexpected success" "unexpectedly succeeded"
STUB='sleep 5'; export STUB
PROBE_TIMEOUT=1 run expect_errno "timeout" ENOENT - x;       verdict bad "timeout" "TIMEOUT"
STUB='kill -SEGV $$'; export STUB
run expect_errno "crash" ENOENT - x;                         verdict bad "crash" "no RESULT line"
STUB='echo usage >&2; exit 2'; export STUB
run expect_errno "usage error" ENOENT - x;                   verdict bad "usage error" "no RESULT line"
STUB='echo "RESULT stage=read errno=ECONNRESET"; exit 1'; export STUB
run expect_errno "disconnect" EACCES - x;                    verdict bad "disconnect" "transport failure ECONNRESET"
run expect_errno "disconnect wanted" ECONNRESET - x;         verdict ok  "disconnect, if that is the intent" ""
STUB='echo "RESULT stage=read errno=ESTALE"; exit 1'; export STUB
run expect_errno "stale" EIO - x;                            verdict bad "stale mount" "transport failure ESTALE"

# server evidence
STUB='echo "RESULT stage=write errno=EIO"; exit 1'; export STUB
run expect_errno "no server evidence" EIO "Invalid argument" x
verdict bad "refusal with no Rerror in the log" "no Rerror"
STUB='echo "[2.000]   127.0.0.1:1 T118 -> Rerror \"Invalid argument\"" >> "$LOG"; echo "RESULT stage=write errno=EIO"; exit 1'; export STUB
run expect_errno "server evidence" EIO "Invalid argument" x; verdict ok  "refusal with Rerror in the log" ""
STUB='echo "[2.000]   127.0.0.1:1 T118 -> Rerror \"other text\"" >> "$LOG"; echo "RESULT stage=write errno=EIO"; exit 1'; export STUB
run expect_errno "wrong text" EIO "Invalid argument" x;      verdict bad "different Rerror text" "no Rerror"
STUB='echo "RESULT stage=write errno=EIO"; exit 1'; export STUB
run expect_errno "text skipped" EIO - x;                      verdict ok  "text check skipped with -" ""
# an OLD Rerror line must not count for a later call
printf '[3.000]   127.0.0.1:1 T118 -> Rerror "Old"\n' >> "$LOG"
run expect_errno "old line" EIO "Old" x;                      verdict bad "stale log line is not evidence" "no Rerror"

# connection identity
STUB='echo "[4.000] close  127.0.0.1:1 (peer left)" >> "$LOG"; echo "RESULT stage=open errno=ENOENT"; exit 1'; export STUB
run expect_errno "reconnect" ENOENT - x;                      verdict bad "connection closed during call" "connection changed"

# session survival and unchanged state
STUB='echo "RESULT stage=open errno=ENOENT"; exit 1'; export STUB
dead() { return 1; }; alive() { return 0; }
ALIVE=dead run expect_errno "dead" ENOENT - x;                verdict bad "session dead after refusal" "no longer functional"
ALIVE=alive run expect_errno "alive" ENOENT - x;              verdict ok  "session alive" ""
echo 0 > "$T/state"
STUB='echo 1 > "$T/state"; echo "RESULT stage=open errno=ENOENT"; exit 1'; export STUB
STATE_CMD='cat "$T/state"' run expect_errno "state" ENOENT - x; verdict bad "state changed" "state changed"
STUB='echo "RESULT stage=open errno=ENOENT"; exit 1'; export STUB
STATE_CMD='cat "$T/state"' run expect_errno "state kept" ENOENT - x; verdict ok "state unchanged" ""

# observe_errno: records without judging the errno, still demands evidence
STUB='echo "[5.000]   127.0.0.1:1 T110 -> Rerror \"protocol botch\"" >> "$LOG"; echo "RESULT stage=stat errno=EIO"; exit 1'; export STUB
run observe_errno "observe" "protocol botch" x;                verdict ok  "observe records the errno" "OBSERVED.*errno=EIO"
STUB='echo "RESULT stage=stat errno=EIO"; exit 1'; export STUB
run observe_errno "observe" "protocol botch" x;                verdict bad "observe still needs the server evidence" "no Rerror"
STUB='sleep 5'; export STUB
PROBE_TIMEOUT=1 run observe_errno "observe" - x;               verdict bad "observe rejects a timeout" "TIMEOUT"
ALIVE=dead STUB='echo "RESULT ok"' run observe_errno "observe" - x; verdict bad "observe needs a live session" "no longer functional"

echo 0 > "$T/state"
STUB='echo 1 > "$T/state"; echo "RESULT stage=truncate errno=EIO"; exit 1'; export STUB
STATE_CMD='cat "$T/state"' run observe_errno "observe state" - x; verdict bad "observe: state changed" "state changed"

# ---- the real probe on a scratch directory ---------------------------------
PROBE=$REAL_PROBE; unset STUB LOG
D=$T/d; mkdir "$D"; echo hi > "$D/file"; mkdir "$D/sub"
probe_is() { # want-line-regex args...
  local want=$1 out; shift
  out=$("$REAL_PROBE" "$@" 2>&1); if [[ "$out" =~ $want ]]; then pass=$((pass+1)); else fail=$((fail+1)); echo "FAIL  probe $*: got '$out' want /$want/"; fi; }
probe_is '^RESULT stage=stat errno=ENOENT$'   stat "$D/missing"
probe_is '^RESULT stage=chdir errno=ENOTDIR$' chdir "$D/file"
probe_is '^RESULT stage=open errno=EISDIR$'   open "$D/sub" wronly
probe_is '^RESULT stage=mkdir errno=EEXIST$'  mkdir "$D/sub"
probe_is '^RESULT stage=open errno=ENOENT$'   open "$D/nodir/x" wronly,creat
probe_is '^RESULT ok$'                        open "$D/new" wronly,creat,trunc "data"
probe_is '^RESULT ok$'                        read "$D/new"
probe_is '^RESULT ok$'                        pwrite "$D/new" 100 10
probe_is '^RESULT ok$'                        opendir "$D"
probe_is '^RESULT ok$'                        truncate "$D/new" 5
probe_is '^RESULT stage=truncate errno=ENOENT$' truncate "$D/none" 5
probe_is '^RESULT stage=unlink errno=ENOENT$' unlink "$D/zzz"
[ "$(wc -c < "$D/new")" = 5 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  pwrite size"; }
"$REAL_PROBE" bogus x >/dev/null 2>&1; [ $? = 2 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  usage exit"; }
"$REAL_PROBE" open "$D/file" nonsense >/dev/null 2>&1; [ $? = 2 ] && pass=$((pass+1)) || { fail=$((fail+1)); echo "FAIL  bad flags exit"; }

echo "test_errno_oracle: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
