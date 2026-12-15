#!/bin/bash
# Unprivileged 9P smoke test over plain TCP (M003-B). Read-only: it writes
# nothing to the server's resources. Needs only bash (/dev/tcp), dd, od and
# timeout. Not a Linux mount test and not a replacement for one.
#
#   tools/smoke9p.sh HOST PORT [--profile board|any]
#
# Sequence, every reply validated (type, tag, size, fields, content):
#   Tversion  Tattach  Twalk(version)  Topen  Tread  Tread@EOF  Tstat  Tclunk
#   Twalk(gpio/led, gpio/led_requested, gpio/button, status) + Topen + Tread
#   negative cases: unknown name, unopened fid, unknown fid, fid in use
# Profile `board`: the content of the embedded board provider (docs/esp32.md).
# Profile `any`: structure only (for the POSIX synthetic server).
# Exit 0 = every check passed; 1 = a check failed; 2 = could not run.
set -u
host=${1:-}; port=${2:-}; profile=board
[ -n "$host" ] && [ -n "$port" ] || { echo "usage: smoke9p.sh HOST PORT [--profile board|any]" >&2; exit 2; }
shift 2
while [ $# -gt 0 ]; do
    case "$1" in --profile) profile=${2:-}; shift 2 ;; *) echo "unknown argument $1" >&2; exit 2 ;; esac
done
case "$profile" in board|any) ;; *) echo "bad profile" >&2; exit 2 ;; esac

exec 3<>"/dev/tcp/$host/$port" 2>/dev/null || { echo "cannot connect to $host:$port" >&2; exit 2; }
fails=0; n=0
pass() { n=$((n+1)); }
fail() { n=$((n+1)); fails=$((fails+1)); echo "FAIL: $*"; }
chk()  { if [ "$2" = "$3" ]; then pass; else fail "$1: got '$2', expected '$3'"; fi; }

le16() { printf '%02x%02x' $(($1 & 255)) $((($1 >> 8) & 255)); }
le32() { printf '%02x%02x%02x%02x' $(($1 & 255)) $((($1 >> 8) & 255)) $((($1 >> 16) & 255)) $((($1 >> 24) & 255)); }
le64() { le32 $(($1 & 0xffffffff)); le32 $(($1 >> 32)); }
hexstr() { printf '%s' "$1" | od -An -v -tx1 | tr -d ' \n'; }
str() { local h; h=$(hexstr "$1"); le16 ${#1}; printf '%s' "$h"; }
rd16() { local h=$1 o=$2; echo $((16#${h:$((2*o+2)):2}${h:$((2*o)):2})); }
rd32() { local h=$1 o=$2; echo $((16#${h:$((2*o+6)):2}${h:$((2*o+4)):2}${h:$((2*o+2)):2}${h:$((2*o)):2})); }
unhex() { local h=$1 out="" i; for ((i = 0; i < ${#h}; i += 2)); do out+="\\x${h:$i:2}"; done; printf '%b' "$out"; }

# request TYPE TAG BODYHEX -> sends; reply frame hex in $R
request() {
    local type=$1 tag=$2 body=$3 total
    total=$((7 + ${#body} / 2))
    local hex; hex="$(le32 $total)$(printf '%02x' "$type")$(le16 "$tag")$body"
    unhex "$hex" >&3
    R=$(readframe) || return 1
}
readbytes() { timeout 5 dd bs=1 count="$1" iflag=fullblock <&3 2>/dev/null | od -An -v -tx1 | tr -d ' \n'; }
readframe() {
    local h4 size rest
    h4=$(readbytes 4); [ ${#h4} -eq 8 ] || return 1
    size=$(rd32 "$h4" 0)
    [ "$size" -ge 7 ] && [ "$size" -le 65536 ] || return 1
    rest=$(readbytes $((size - 4))); [ ${#rest} -eq $(( (size - 4) * 2 )) ] || return 1
    printf '%s%s' "$h4" "$rest"
}
rtype() { echo $((16#${R:8:2})); }
rtag()  { rd16 "$R" 5; }
rsize() { rd32 "$R" 0; }
# expect reply type T for tag G
expect() { # label type tag
    if [ -z "${R:-}" ]; then fail "$1: no reply"; return 1; fi
    chk "$1 size field" "$(rsize)" $(( ${#R} / 2 ))
    chk "$1 tag" "$(rtag)" "$3"
    if [ "$(rtype)" != "$2" ]; then
        if [ "$(rtype)" = 107 ]; then fail "$1: Rerror '$(unhex "${R:18}" | tr -c '[:print:]' '?')'"; else fail "$1: reply type $(rtype), expected $2"; fi
        return 1
    fi
    pass
}
NOFID=ffffffff

# --- version, attach ---------------------------------------------------------
R=; request 100 65535 "$(le32 4096)$(str 9P2000)" || fail "Tversion: no reply"
if expect Rversion 101 65535; then
    msz=$(rd32 "$R" 7); [ "$msz" -ge 256 ] && [ "$msz" -le 4096 ] && pass || fail "Rversion msize $msz out of range"
    chk "Rversion version" "$(unhex "${R:26}")" 9P2000
    chk "Rversion string length" "$(rd16 "$R" 11)" 6
fi
request 104 1 "$(le32 1)$NOFID$(str smoke)$(str '')"
if expect Rattach 105 1; then chk "Rattach size" "$(rsize)" 20; chk "Rattach qid type (dir)" "${R:14:2}" 80; fi

# walk FID NEWFID names... -> sets R; checks nwqid
walk() { # fid newfid tag names...
    local fid=$1 nf=$2 tag=$3; shift 3
    local body="$(le32 "$fid")$(le32 "$nf")$(le16 $#)" nm
    for nm in "$@"; do body+=$(str "$nm"); done
    request 110 "$tag" "$body"
}
read_all() { # fid tag -> $DATA (text), $COUNT; also verifies EOF read
    local fid=$1 tag=$2 cnt
    request 116 "$tag" "$(le32 "$fid")$(le64 0)$(le32 4096)"
    expect "Rread fid $fid" 117 "$tag" || { DATA=; COUNT=-1; return 1; }
    cnt=$(rd32 "$R" 7); COUNT=$cnt
    chk "Rread fid $fid size" "$(rsize)" $((11 + cnt))
    DATA=$(unhex "${R:22:$((cnt*2))}"; printf x); DATA=${DATA%x}   # keep trailing newlines
    request 116 $((tag + 1)) "$(le32 "$fid")$(le64 "$cnt")$(le32 4096)"
    expect "Rread fid $fid at EOF" 117 $((tag + 1)) && chk "EOF read count fid $fid" "$(rd32 "$R" 7)" 0
}
open_ro() { request 112 "$2" "$(le32 "$1")00"; expect "Ropen fid $1" 113 "$2" && chk "Ropen size fid $1" "$(rsize)" 24; }
clunk() { request 120 "$2" "$(le32 "$1")"; expect "Rclunk fid $1" 121 "$2" && chk "Rclunk size" "$(rsize)" 7; }
stat_len() { # fid tag -> $SLEN
    request 124 "$2" "$(le32 "$1")"
    expect "Rstat fid $1" 125 "$2" || { SLEN=-1; return; }
    SLEN=$(rd32 "$R" 42)
}

# --- /version: walk, open, read, stat consistency ----------------------------
walk 1 2 10 version
if expect "Rwalk version" 111 10; then chk "Rwalk nwqid" "$(rd16 "$R" 7)" 1; chk "Rwalk size" "$(rsize)" 22; fi
open_ro 2 11
read_all 2 12
stat_len 2 14
chk "stat length equals the bytes read (version)" "$SLEN" "$COUNT"
[ "$COUNT" -gt 0 ] && pass || fail "version is empty"
case "$DATA" in *$'\n') pass ;; *) fail "version does not end with a newline" ;; esac
if [ "$profile" = board ]; then
    [[ "$DATA" =~ ^embedded-9p\ esp32\ [[:graph:]]+$'\n'protocol=9P2000\ msize=[0-9]+\ fids=[0-9]+$'\n'sdk=[[:print:]]+$'\n'$ ]] && pass || fail "version content: '$(printf '%s' "$DATA" | tr -c '[:print:]' '?')'"
else
    [[ "$DATA" == embedded-9p* ]] && pass || fail "version does not start with embedded-9p"
fi
clunk 2 16

# --- state files -----------------------------------------------------------------
check_state() { # label fid tag
    read_all "$2" "$3"
    chk "$1 length" "$COUNT" 2
    [[ "$DATA" =~ ^[01?]$'\n'$ ]] && pass || fail "$1 content '$(printf '%s' "$DATA" | tr -c '[:print:]' '?')'"
    stat_len "$2" $(($3 + 2)); chk "$1 stat length" "$SLEN" 2
}
walk 1 3 20 gpio led
expect "Rwalk gpio/led" 111 20 && chk "Rwalk gpio/led nwqid" "$(rd16 "$R" 7)" 2
open_ro 3 21; check_state "gpio/led" 3 22; clunk 3 26
if [ "$profile" = board ]; then
    walk 1 4 30 gpio led_requested; expect "Rwalk gpio/led_requested" 111 30; open_ro 4 31; check_state "gpio/led_requested" 4 32; clunk 4 36
    walk 1 7 70 gpio led_applied; expect "Rwalk gpio/led_applied" 111 70; open_ro 7 71; check_state "gpio/led_applied" 7 72; clunk 7 76
    walk 1 5 40 gpio button; expect "Rwalk gpio/button" 111 40; open_ro 5 41; check_state "gpio/button" 5 42; clunk 5 46
fi
walk 1 6 50 status; expect "Rwalk status" 111 50; open_ro 6 51; read_all 6 52
stat_len 6 54; chk "status stat length equals the bytes read" "$SLEN" "$COUNT"
if [ "$profile" = board ]; then
    chk "status length" "$COUNT" 96
    [[ "$DATA" =~ ^up=[0-9]{8}s\ led_req=[01?]\ led_app=[01?]\ led_cnf=[01?]\ out=[UPI-]\ btn=[01?]\ wr_ok=[0-9]{6}\ wr_bad=[0-9]{6}\ ap_rej=[0-9]{6}$'\n'$ ]] && pass || fail "status format: '$(printf '%s' "$DATA" | tr -c '[:print:]' '?')'"
fi
clunk 6 56

# --- negative cases: errors, not hangs, and the session stays usable ----------
walk 1 7 60 does-not-exist
if [ -n "${R:-}" ]; then
    # 9P2000: walking a first element that does not exist is an Rerror
    chk "unknown name reply type" "$(rtype)" 107; chk "unknown name tag" "$(rtag)" 60
else fail "unknown name: no reply"; fi
request 116 61 "$(le32 7)$(le64 0)$(le32 10)"          # fid 7 is not in use (never made, or already clunked)
chk "read of an unknown fid is Rerror" "$(rtype)" 107
walk 1 8 62 version
request 116 63 "$(le32 8)$(le64 0)$(le32 10)"          # fid 8 is not open
chk "read of an unopened fid is Rerror" "$(rtype)" 107
walk 1 8 64 version                                    # newfid 8 already in use
chk "walk to a fid in use is Rerror" "$(rtype)" 107
clunk 8 65
request 120 66 "$(le32 8)"                              # clunk twice
chk "second clunk is Rerror" "$(rtype)" 107
walk 1 9 67 version; expect "session still answers after errors" 111 67; clunk 9 68

exec 3<&- 3>&-
echo "smoke9p ($profile): $((n - fails))/$n checks passed"
[ "$fails" -eq 0 ]
