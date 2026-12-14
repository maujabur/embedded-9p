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
scripts' `SUDO` variable. `SUDO`, `MOUNTINFO`, `PROBE_PREFIX` and `PROBE_GUARD` are
test hooks: they are honoured ONLY when `E9P_TEST_STUBS=1` (set by the
unprivileged tests, never for a real run). Without it any other value aborts
the script (exit 2), and the real `sudo` and `/proc/self/mountinfo` are used.
A stub run prints `STUB MODE` and can never be mistaken for a real one.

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
| 10 | `sudo <run-dir>/bin/errno_probe read /mnt/e9p/secret`, `... opendir /mnt/e9p/private`, `... open /mnt/e9p/version wronly` | smoke phase functional, exactly these three | root cases only. `read` and `opendir` only read; the third opens the file for WRITING without creating, truncating or writing anything (`wronly`, no `creat`/`trunc`, no data). Before EACH call a guard checks the SHA-256 taken right after this run's build (recorded once, never redefined), owner = invoking user, not group/world writable, location `<run-dir>/bin/errno_probe`, that `/mnt/e9p` is still our registered mount, and that the arguments are one of these three. A privileged probe without a guard is refused. |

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

# F. Recovery phase (kill/freeze/restart). Its scenarios (called F-A to F-E
#    below) start from the mount the script itself made at the top; each later
#    scenario re-mounts only after the previous mount was released and verified.
MSIZE=4096 tests/mount_smoke.sh -p recovery
```

Exactly two mount points and one set of options are used, in this order:

| Point | Used by | Options |
|---|---|---|
| `/mnt/e9p` | runs A, B, C, D, F and the first mount of E | `-t 9p 127.0.0.1 /mnt/e9p -o trans=tcp,port=5640,version=9p2000,cache=none,msize=<MSIZE>[,extra]` (the exact line is printed in `results.txt`) |
| `/mnt/e9p2` | run E only, expected to be REFUSED | same options with `msize=4096` |

Nothing else is mounted. The scripts must be started from a clean checkout at
the SHA under test, one run at a time, as the invoking (non-root) user.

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

## 4. Failure handling, stop and escalation rules

The scripts never resolve doubt by acting. They stop, keep the evidence and
print `ABORT:` or `RESIDUE:`. Then the operator stops too.

**Stop immediately and escalate to the responsible person (005 / 00i)** on any
of: an `ABORT:` line of any kind; a `RESIDUE:` line; `FAIL  cleanup left
residue`; a mount point that is not in the state the scripts printed; a
mountinfo entry at `/mnt/e9p` or `/mnt/e9p2` whose identity differs from the
`INFO  acquired mount ... (identity ID:MAJ:MIN:9p)` line; any mount below
either point; an unreadable `/proc/self/mountinfo`; a process listed as
`RESIDUE`; or any behavior not described here.

What the scripts do by themselves, and nothing more:

* before every umount (plain, forced or lazy): the mountinfo must be readable,
  the mount at the point must be exactly the one this run registered, and no
  mount may exist below it. Otherwise nothing is unmounted and the registry
  keeps the entry (reported as `RESIDUE`);
* lazy/forced umount is by design in recovery scenarios F-D and F-E and as a
  fallback only after a failed plain umount, on the same checks;
* the exit status is non-zero whenever cleanup left anything behind, even if
  every test passed.

**Manual recovery is not a script step.** After an `ABORT` or `RESIDUE`, do NOT
run `umount` by path. First compare `grep -E ' /mnt/e9p2? ' /proc/self/mountinfo`
with the registered identity in `results.txt`, confirm that nothing is mounted
below, and list the run's processes by the pids in `results.txt` (pid and start
time are recorded; do not select by name). Only if identity and descendants
are certain may the owner issue a plain `umount` of that point. If there is any
doubt, leave it as it is and ask the owner: an unmount by path can hit exactly
the mount the script refused to touch. A process "should have exited" is not an
observation: look.

Keep `build/mount-run/<UTC>-<pid>-<phase>/` and `build/mount-admission/...`
(results, server log, digests). Do not delete or reuse them.

### Findings status (M002-C-R / M002-D)

Blocking before any run, closed in M002-D (each has a failing-before test):
simultaneous setup/send deadlines (R4), recovery phase F transition and mount
life cycle (R1), descendant/unreadable mountinfo/cleanup-status (R1), errno
classification and exclusive result grammars (R2), digest and allow-list of the
root probe (R2), admission accounting and monotonic interval.

Open and deferred, with reasons, none of which blocks a run: see the M002-D
report ("Deferred").

## 5. Limits of this evidence

A passing set shows that this host's kernel client (record `uname`) works with
this build over loopback. It does not show behavior on Wi-Fi, on lwIP, with
other kernels, with `cache=loose`, with concurrent mounts beyond `--conns`, or
any physical effect. The setup window default (10 s) was not measured on a
real device.
