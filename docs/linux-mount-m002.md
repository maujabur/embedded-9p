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

## 0. What to authorize

| Command | Why | Scope |
|---|---|---|
| `sudo modprobe 9pnet_fd 9p` | load the client modules | kernel modules, volatile |
| `sudo mkdir -p /mnt/e9p` | mount point | only if absent |
| `sudo mount -t 9p 127.0.0.1 /mnt/e9p -o ...` / `sudo umount` | the test | one mount at a time |
| `sudo <build>/errno_probe ...` | three "root must be refused" cases | read/opendir/open only |

The scripts refuse to start if `/mnt/e9p` is already a mount point or not
empty, or if TCP port 5640 is in use, and unmount on exit (plain `umount`
first, `-f -l` only as recovery). They build into `build/plain` inside the
repository.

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
MSIZE=8192 SERVER_ARGS="--msize 4096 --conns 1 --waiting 1" tests/mount_smoke.sh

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

Runs A, B, F: every `PASS` line of a refusal now names its errno and, for the
root cases and the led/scratch writes, the server's Rerror text. A timeout, a
disconnect or a local failure is a `FAIL` with its reason. Expected errnos
come from earlier measured runs (docs/results/functional-*.txt): `EIO` for the
led write the server refuses with `Invalid argument`, `ENOSPC` at scratch
capacity, `ENOTDIR`, `ENOENT`, `EACCES`, and `EPERM` for `chmod`. If a run
shows a different errno, that is a finding to report, not a reason to edit
the expectation silently.

M04: the report quotes, per run, the `INFO client_requested_msize=...
server_max_msize=... negotiated_msize=...` line, so a frame count is never
attributed to the wrong profile.

Run E: first mount unaffected, second refused after about the grace period
(3036 ms was measured before M002; the figure is only a reference).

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
