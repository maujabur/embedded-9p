# SPDX-License-Identifier: MIT
# shellcheck shell=bash
#
# Guard for the three read-only probes that tests/mount_smoke.sh may run as
# root (M002-D R2, M002-E). Source after lib_mount_owner.sh. Used as
# PROBE_GUARD by tests/lib_errno_oracle.sh immediately before EVERY privileged
# invocation. Expects: MNT, OUT, PROBE (this run's own build), PROBE_SHA (the
# digest taken right after the build), and SUDO from lib_mount_owner.sh.
#
# Everything uncertain refuses: a missing or malformed reference digest, a
# digest that cannot be computed now, an unreadable mountinfo, any mount BELOW
# the mount point (the parent identity says nothing about what covers the
# object that root is about to open), another operation than the three below.
# shellcheck disable=SC2034  # GUARD_WHY is read by tests/lib_errno_oracle.sh
root_probe_guard() {
  local d allowed=0 a rc
  GUARD_WHY=""
  [ "${E9P_TEST_STUBS:-0}" = 1 ] || [ "$SUDO" = sudo ] || { GUARD_WHY="SUDO is not plain sudo"; return 1; }
  [[ ${PROBE_SHA:-} =~ ^[0-9a-f]{64}$ ]] || { GUARD_WHY="no valid reference digest of the probe was recorded after the build"; return 1; }
  _owned_still "$MNT" || { GUARD_WHY="mount: $PRE_WHY"; return 1; }
  mount_descendants "$MNT"; rc=$?
  case $rc in
    0) GUARD_WHY="a mount exists below $MNT: the objects root would open may not be the server's"; return 1;;
    1) ;;
    *) GUARD_WHY="mountinfo is unreadable: cannot show that nothing covers the probed objects"; return 1;;
  esac
  d=$(sha256_file "$PROBE") || { GUARD_WHY="cannot compute a valid digest of the probe now"; return 1; }
  [ "$d" = "$PROBE_SHA" ] || { GUARD_WHY="probe digest differs from the one taken after the build"; return 1; }
  [ "$(stat -c %u "$PROBE")" = "$(id -u)" ] || { GUARD_WHY="probe not owned by the invoking user"; return 1; }
  case $(stat -c %A "$PROBE") in ?????w*|????????w*) GUARD_WHY="probe is group/world writable"; return 1;; esac
  case $PROBE in "$OUT"/bin/errno_probe) ;; *) GUARD_WHY="probe is not this run's own build"; return 1;; esac
  for a in "read $MNT/secret" "opendir $MNT/private" "open $MNT/version wronly"; do
    [ "$a" = "$*" ] && allowed=1
  done
  [ "$allowed" = 1 ] || { GUARD_WHY="operation '$*' is not one of the three approved read-only root probes"; return 1; }
}
