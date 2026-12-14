# Linux v9fs validation after M001 and M002: procedure

Status: **prepared, not executed.** Nothing in M002 mounted anything. This is
the procedure to run once 00i authorizes `modprobe`, `mount` and `umount`
(the same privilege the existing scripts use, nothing else: no netns, no
`tc`, no sysctl, no installation). Everything here is a socket or kernel-client
test of the host; none of it is hardware validation and none of it says
anything about lwIP.

The last mount evidence in [linux-mount.md](linux-mount.md) predates M001
(kernel 6.12.113, git 48d7300 and earlier), so it says nothing about typed
session storage, the unified truncate policy, UTF-8 validation, the setup
window, the accept budget or socket option checks.

## 0. What to authorize (complete list of privileged operations)

Every privileged command the scripts can issue, one line each. Anything not
listed here is not authorized and not issued. All of them run through the
scripts' `SUDO` variable (default `sudo`), which is also how the unprivileged
tests (`tests/test_script_guards.sh`) replace it with a stub.

| # | Command | Used by | Condition / scope |
|---|---|---|---|
| 1 | `sudo modprobe 9pnet_fd` | smoke, admission | separate call, volatile kernel module load |
| 2 | `sudo modprobe 9p` | smoke, admission | separate call |
| 3 | `sudo mkdir /mnt/e9p` | smoke, admission | only if the directory does not exist |
| 4 | `sudo mkdir /mnt/e9p2` | admission only | only if absent |
| 5 | `sudo timeout -k 2 30 mount -t 9p 127.0.0.1 /mnt/e9p -o ...` | smoke, admission | one mount at a time; only after `/mnt/e9p` was proven not to be a mount point or to have mounts below it |
| 6 | `sudo timeout -k 2 30 mount -t 9p 127.0.0.1 /mnt/e9p2 -o ...` | admission only | EXPECTED TO FAIL (that is the test); refused if `/mnt/e9p2` is busy beforehand |
| 7 | `sudo umount /mnt/e9p` (and `/mnt/e9p2` if it unexpectedly mounted) | smoke, admission | only a mount THIS run created, only while its mountinfo identity (mount id, device, fstype) is unchanged |
| 8 | `sudo umount -f -l <same>` | smoke recovery phases D and E, and recovery after a failed plain umount | same identity rule; used by design in D/E (client leaves with fids open); otherwise only after the plain umount failed |
| 9 | `sudo rmdir /mnt/e9p` / `/mnt/e9p2` | cleanup | only directories this run created, only if no longer a mount |
| 10 | `sudo <run-dir>/bin/errno_probe read\|opendir\|open ... ` | smoke phase functional, three cases | root cases only; READ-ONLY (`read /mnt/e9p/secret`, `opendir /mnt/e9p/private`, `open /mnt/e9p/version wronly` with no create/truncate flag). The binary must be the one built for this run: checked by digest, owner (the invoking user) and not group/world writable, and `/mnt/e9p` must still be our mount, immediately before each call |

Not authorized and never issued: netns, `tc`, sysctl, installation, serial,
flashing, changes to any existing mount. `tests/netns_silent_loss.sh` stays out
of scope (it needs `ip netns` and `tc`); its cleanup was only made ownership-
safe in M002-C, not executed.

### Ownership rules the scripts enforce (tests/lib_mount_owner.sh)

* Preconditions run first, with **no cleanup trap installed**: a busy mount
  point (or any mount below it), a non-empty directory, a taken port, a dirty
  working tree (unless `ALLOW_DIRTY=1`, which is recorded) or a failing build
  end the script having touched nothing of anyone's.
* A mount is registered only after our own `mount` succeeded and exactly one
  new 9p entry appeared at the path. Cleanup works only from that registry:
  with nothing registered it unmounts nothing. A different or stacked mount at
  our path is reported (`ABORT`) and left alone.
* The server and any background client are tracked by pid **and** process
  start time (no `pgrep` by name); a stopped server is resumed before any
  umount; waits are bounded and kill escalates TERM then KILL; leftovers are
  reported as `RESIDUE`. The listener on the port must be our own child.
* Each run has its own output directory
  (`build/mount-run/<UTC>-<pid>-<phase>/`, `build/mount-admission/...`) and its
  own fresh build of the server and probe, whose SHA-256 are printed. Nothing
  from an earlier run is overwritten or reused.

## 1. Preconditions to record first

```sh
git rev-parse HEAD && git status --porcelain      # must be clean; record the SHA
uname -srvm; gcc --version | head -1
make CC=gcc SAN=1 test                            # host tests green at this SHA
tests/test_errno_oracle.sh build/errno_probe      # oracle self-test (after make test)
```

Each script prints these itself (`record_env`: full SHA, "UNCOMMITTED CHANGES"
warning, kernel, tool versions, build flags), the three msize values
(`client_requested_msize`, `server_max_msize`, `negotiated_msize` from
`/proc/mounts`) and the effective mount options. Keep `results.txt` and
`server.log` of every run; a result whose SHA is dirty is not reproducible.

## 2. Runs, in this order

```sh
# A. Regression: the old functional list, ESP candidate profile (server 4096,
#    client asks 8192, expect negotiated 4096). Now with intended-errno oracles.
#    EXPECT_NEGOTIATED makes anything but 4096 a failure (never assumed).
EXPECT_NEGOTIATED=4096 MSIZE=8192 SERVER_ARGS="--msize 4096 --conns 1 --waiting 1" \
  tests/mount_smoke.sh

# B. Same at msize 4096, and the default 8192, to keep the three values apart.
MSIZE=4096 tests/mount_smoke.sh
tests/mount_smoke.sh

# C. Length/append/truncate/tail phase (covers the M001 C05-C07 behaviors)
MSIZE=4096 SERVER_ARGS="--msize 4096 --conns 1 --waiting 1" tests/mount_smoke.sh -p length

# D. M002 phase: setup window + M001-R cases + invalid names. Short window so
#    it is quick; the mount handshake itself must still succeed inside it.
SERVER_ARGS="--conns 4 --waiting 1 --grace-ms 3000 --setup-ms 3000" \
  tests/mount_smoke.sh -p m002

# E. Admission against the real client (second mount refused after the grace)
tests/mount_admission.sh

# F. Recovery phase (kill/freeze/restart), unchanged semantics
MSIZE=4096 tests/mount_smoke.sh -p recovery
```

Do not run `tests/netns_silent_loss.sh`: it needs `ip netns` and `tc` and is
outside this authorization.

## 3. What each run must show (pass criteria)

Run D, the new evidence:

| Check | Pass when |
|---|---|
| mount with `--setup-ms 3000` | mounts; the handshake is inside the window |
| established idle | after 6 s idle (> 3 s window) `cat version` still works; the log has no `setup deadline expired` |
| silent TCP client | `cat <&7` sees EOF (rc 0, not a timeout) between about 2.8 s and 4.5 s after connecting; exactly one `setup deadline expired` in the log; the mount keeps working |
| listing | `ls /mnt/e9p` = `gpio pattern private scratch secret sink status version` |
| led | `echo 1 > led` reads 1, `echo 0 > led` reads 0 |
| scratch short rewrite | `abcdef\n` (size 7) then `hi\n`: content `hi`, size 3 (no stale tail) |
| scratch append | content `hi|more|`, size 8 |
| scratch truncate | `truncate -s 3`: `hi|`, size 3. `truncate -s 6`: bytes `68690a000000`, size 6. `: >`: size 0 |
| refused truncate | `truncate -s 20000`: the server logs `Rerror "No space left on device"`; content `keep` and size 5 unchanged; the errno the kernel reports is **recorded, not asserted** |
| invalid name (byte 0xFF) | the real errno is **recorded** (INFO line). Required: the probe finishes, the session survives, no reconnect (no new admit/close) |

For the invalid-name case the unit tests only prove the server answers
`protocol botch` and stays up; the kernel's errno mapping must not be
presumed. Report what was observed.

Runs A, B, F: every refusal line now means: the probe ended by itself with one
well-formed result, at the expected syscall and errno; where the server must
be the source (root cases, led and scratch writes, the truncate) the server
logged the expected Rerror for that request type inside the probe's own time
window; the session answered before and after; every state file was read
successfully before and after and has the same size, mode and SHA-256;
refused creations left nothing behind; and the server logged no admit/close
from the first check to the last. A timeout, crash, disconnect, short write,
success or local failure is a `FAIL` with its reason. Expected errnos come from
earlier measured runs (docs/results/functional-*.txt): `EIO` for the led write
the server refuses with `Invalid argument`, `ENOSPC` at scratch capacity,
`ENOTDIR`, `ENOENT`, `EACCES`, and `EPERM` for `chmod`. They are carried over
unchanged; a different errno is a finding to report, not a reason to edit the
expectation. Recovery phase lines that are only `INFO` are measurements, not
passes, and are not counted as errno tests.

M04: each run prints and checks `client_requested_msize`, `server_max_msize`,
the `Tversion`/`Rversion` pair the server logged (`wire_tversion`,
`wire_rversion`), and `negotiated_msize` from the live mount line. Unknown or
non-numeric values, a wire request different from the mount option, or a
negotiated value different from min(requested, server max) FAIL the run
(`msize values known and consistent`). Historical results in `docs/results`
were produced before this and are not re-derived (docs/results/README.md).

Run E (admission): passes only if the second `mount` exits with status 32
(a timeout 124 or a sudo/local error does not count), takes about the grace
period (2.8 to 6 s here), no second mount exists, the server log shows exactly
one `refuse ... (grace period expired)` and no other refusal for the window,
the first session saw no admit/close, and the first mount still reads.

## 4. Failure handling

* Any `ABORT:` line (not a 9p mount) means a test must not continue: stop.
* If the script dies leaving a mount: `sudo umount /mnt/e9p`; only if that
  hangs, `sudo umount -f -l /mnt/e9p`. The server process exits with the script.
* Do not delete `build/mount-run`; attach `results.txt` and `server.log` to
  the report.

## 5. Limits of this evidence

A passing set shows that this host's kernel client (record `uname`) works with
this build over loopback. It does not show behavior on Wi-Fi, on lwIP, with
other kernels, with `cache=loose`, with concurrent mounts beyond `--conns`, or
any physical effect. The setup window default (10 s) was not measured on a
real device.
