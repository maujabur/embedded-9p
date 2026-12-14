#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Inert replacement for "sudo" in the unprivileged tests (E9P_TEST_STUBS=1).
# It performs NO privileged action: "mount" and "umount" only edit the fake
# mountinfo file $MOUNTINFO; mkdir/rmdir act on directories the test owns;
# everything else is only logged. The scripts under test refuse to use it
# unless E9P_TEST_STUBS=1.
#
# Behaviour switches (environment):
#   STUB_LOG            file receiving one line per call
#   STUB_NEXT_ID        file holding the next fake mount id
#   STUB_MOUNT_FAIL=1   every mount fails (exit 32)
#   STUB_MOUNT_TWICE=1  a mount creates two entries (ambiguous result)
#   STUB_UMOUNT_FAIL=1  a plain umount fails (exit 32); -l/-f still works
#   STUB_UMOUNT_ALWAYS_FAIL=1  every umount fails, lazy included
#   STUB_DESCENDANT=1   a mount also creates an independent mount below it
#   STUB_HOLD_PORT=N    a (non-refused) mount also opens ONE idle TCP connection
#                       to 127.0.0.1:N, as a kernel client would, from a helper
#                       whose pid is appended to $STUB_HOLDER_PIDS (the test
#                       kills it afterwards); it holds the server's only slot
#   STUB_REFUSE_MNT=DIR a mount of DIR connects to STUB_REFUSE_PORT, waits for
#                       the server to close it (or 15 s) and exits 32
echo "$*" >> "${STUB_LOG:?}"
args=("$@")
case ${args[0]} in
  modprobe) exit 0;;
  mkdir) exec mkdir "${args[@]:1}";;
  rmdir) exec rmdir "${args[@]:1}";;
esac
for i in "${!args[@]}"; do
  case ${args[$i]} in
  mount)
    mnt=""; opts=""
    for j in "${!args[@]}"; do
      [ "${args[$j]}" = 127.0.0.1 ] && mnt=${args[$((j+1))]}
      [ "${args[$j]}" = -o ] && opts=${args[$((j+1))]}
    done
    if [ -n "${STUB_REFUSE_MNT:-}" ] && [ "$mnt" = "$STUB_REFUSE_MNT" ]; then
      exec 5<>"/dev/tcp/127.0.0.1/${STUB_REFUSE_PORT:?}"
      timeout 15 cat <&5 >/dev/null
      exit 32
    fi
    [ "${STUB_MOUNT_FAIL:-0}" = 1 ] && exit 32
    if [ -n "${STUB_HOLD_PORT:-}" ]; then
      ( exec 5<>"/dev/tcp/127.0.0.1/$STUB_HOLD_PORT"; sleep 40 ) >/dev/null 2>&1 </dev/null &
      echo $! >> "${STUB_HOLDER_PIDS:?}"
    fi
    id=$(cat "${STUB_NEXT_ID:?}"); echo $((id + 1)) > "$STUB_NEXT_ID"
    echo "$id 29 0:${id} / $mnt rw - 9p 127.0.0.1 rw,${opts}" >> "${MOUNTINFO:?}"
    [ "${STUB_MOUNT_TWICE:-0}" = 1 ] && echo "$((id+500)) 29 0:$((id+500)) / $mnt rw - 9p 127.0.0.1 rw,${opts}" >> "$MOUNTINFO"
    [ "${STUB_DESCENDANT:-0}" = 1 ] && echo "$((id+900)) $id 0:$((id+900)) / $mnt/sub rw - tmpfs none rw" >> "$MOUNTINFO"
    exit 0;;
  umount)
    lazy=0; for a in "${args[@]}"; do [ "$a" = -l ] && lazy=1; done
    [ "${STUB_UMOUNT_ALWAYS_FAIL:-0}" = 1 ] && exit 32
    [ "${STUB_UMOUNT_FAIL:-0}" = 1 ] && [ $lazy = 0 ] && exit 32
    mnt=${args[-1]}
    grep -v " $mnt rw " "$MOUNTINFO" > "$MOUNTINFO.n"; mv "$MOUNTINFO.n" "$MOUNTINFO"
    exit 0;;
  esac
done
exit 0
