# Write-error propagation to the Linux client: diagnostic instrument (M002-G)

Status: **prepared, corrected after audit M002-H (M002-I), not executed.** No mount, no privileged command, no kernel
or mount-option change was made to produce this. It answers the six zero-byte
`write`/`pwrite` returns of the first Linux validation (M002-F phase A, SHA
`65fa7619a1a0762ae2026511ecf674bb5c1cee83`, diagnosis
`coordination/reports/20261215-0140_codex_m002f-a-diagnostico.md`) by making the
next run able to say *which call* carried the error, if any, and what the server
and the state did meanwhile. It changes no expectation and no server behaviour.

M002-I corrects the instrument after the independent audit
[M002-H](../coordination/audits/20261215-1612_codex_m002h-wdiag.md) (findings
H1-H5). What changed is listed in "Corrections of M002-I" below; the criteria,
the server and the historical result of M002-F A (65 passed, six failed) are
untouched.

## What did not change

* The criteria are the historical ones. `expect_errno` still demands the
  intended stage and errno, the server's Rerror inside the probe's own log
  window, an unchanged state, a working session and one connection. A write
  that returns **0 bytes** (or any short count) for a positive request is
  `status=short`, exit 3: it is never accepted as a refusal, with or without a
  later error.
* The server's semantics, the kernel, the mount options and the earlier results
  are untouched. The first-run FAIL stays a FAIL.

## What was added

1. **Probe, call by call** (`tests/errno_probe.c`). With `E9P_PROBE_DIAG=<file>`
   every call appends one line `DIAG v1 step=<call> ret=<value returned>
   errno=<NAME|-> [off=] [want=]`: the return value, the number of bytes written
   (`ret` of write/pwrite), the errno only when `ret < 0`, and the result of
   `close` as its own line (previously ignored after a short or failed write).
   The `RESULT` line, exit codes and grammar are unchanged. Data is never
   recorded, only its length. New operation
   `wseq PATH FLAGS OFFSET DATA [fsync]`: open, **one** write (`OFFSET` `-` =
   `write(2)`, a number = `pwrite(2)`), then `fstat`, optional `fsync`, `close`,
   all attempted even after a failed or short write so that a deferred error has
   a place to show. `DATA` `@N` means N bytes (1..65536); an empty write is a
   usage error. A privileged probe never receives the variable.
2. **Oracle: three verdicts** (`tests/lib_errno_oracle.sh`). `client` (what the
   process saw), `protocol` (the expected Rerror in the window; `n/a` when none
   is demanded), `state` (session, contents, absent paths, same connection).
   All three must pass. A functional failure of `client` no longer hides the
   others: the protocol and state checks still run, provided `SAFE` (a function
   supplied by the script) says the mount is still exactly ours with nothing
   below it. When it does not, `state=SKIPPED`, the case fails, and no further
   operation is made on the mount.
3. **Records** (`DIAG_DIR`, `$OUT/diag/NNN-<case>.txt`): probe arguments (data
   replaced by its length), probe exit status and raw output, the DIAG lines, the
   log window `n0..n1` with the server's own lines, state before/after, verdicts.
4. **Server log** (`src/posix/e9p_tcp.c`, only with `-v`): each request/reply line
   ends with ` [tag=N fid=F off=O count=C rcount=R]` for the request types that
   carry them (fid: walk, open, create, read, write, clunk, remove, stat, wstat;
   off/count: read and write; rcount: the count in Rread/Rwrite). Identifiers and
   numbers only, bounds-checked against the frame's declared size; the existing
   text is a prefix of the line and unchanged (the oracle and `lib_msize.sh`
   match it). This is the only change outside `tests/`, it formats nothing but
   those numbers, and it changes no reply.
5. **Phase `wdiag`** of `tests/mount_smoke.sh`: the minimal trial below.

## The trial (phase wdiag): immediate vs deferred error

Same privileges as phase `functional` minus the three root probes. From the list
in [linux-mount-m002.md](linux-mount-m002.md) section 0 exactly items 1, 2, 3, 5,
7 and 9 (only for `/mnt/e9p`), and item 8 only as the documented recovery after a
failed plain umount. **Item 4 (`mkdir /mnt/e9p2`), item 6 and item 10 are excluded**
(the audit M002-J corrected an earlier reference to "items 1-5"). No netns, tc,
sysctl, installation or module option. **Not run; needs 00i's explicit
authorization of exactly that list and a 005 release.**

```
tests/mount_smoke.sh -p wdiag          # parameters fixed as above (see the interactive procedure)
```

Fixed parameters (those of M002-F A; the script enforces them, it does not
default them): `MSIZE=8192`, `EXPECT_NEGOTIATED=4096`, server
`--msize 4096 --conns 1 --waiting 1`, no `-o`. Anything else is refused before
anything is created, and a negotiation other than 8192 -> 4096 on the wire stops
the run before the first diagnostic write. With 4096 negotiated, the iounit is
4096 - 24 = 4072: a 4072-byte write is exactly one full request, and a 4096-byte
write may travel as 4072 + 24.

Cases, each independent (its own descriptor), none stops the others (a
structural failure does: see below):

| Group | Case | Intent |
|---|---|---|
| controls | LED `1\n` via write(); scratch 1 byte (`A`), 4072 bytes (`B`), 4072 bytes + fsync (`C`) at offset 0 | valid writes must succeed; sizes 1 and iounit (4096 - 24). Each uses a different fill character, so the expected content differs from the reference and from the other controls |
| refusal | LED `2\n` via write(); same + fsync; LED `x` | server refuses (Rerror 118 `Invalid argument`); expected EIO at `write` |
| refusal | scratch 1 byte at 16384; 4096 at 16384; 4096 at 16384 + fsync (scratch full) | server refuses `No space left on device`; expected ENOSPC at `pwrite` |

How to read a record:

| `write`/`pwrite` ret | `fsync` / `close` | Meaning |
|---|---|---|
| -1, errno E | any | **immediate** error reached the process |
| 0 or < want | -1 | the immediate error was lost; a **deferred** one appeared later (which call, which errno) |
| 0 or < want | 0 | no error reached the process at all; the server's Rerror is visible only in the log (protocol=PASS, client=FAIL) |
| = want | any | the server accepted the data (compare with state) |

Verdicts per case: `client` (propagation to the process), `protocol` (the server
answered as intended, with tag/fid/offset/count to match it), `state` (nothing
changed). The same line is printed in `results.txt`.

## Corrections of M002-I (audit M002-H)

| Finding | What was wrong | What the instrument does now | Regression tests |
|---|---|---|---|
| H1 safety | `require_mounted` checked only the initial identity; `SAFE` was consulted only after a negative probe, so controls and the next cases wrote on a mount that had lost its identity or acquired a descendant | `SAFE` (registered identity, no descendant, readable table) is consulted before every preparation, before the preconditions of every case, again immediately before the probe, and after it. Loss of trust before the probe runs nothing (not even the session check). Loss at any point calls the script's stop hook: the body ends and only the protected cleanup (identity-checked umount) follows. Applies to every phase that uses the oracle, not only wdiag | `tests/test_wdiag.sh` (H1), `tests/test_script_e2e.sh` (initial and late descendant at writes 1, 3, 6 and 10, identity change, stacked mount, unreadable table: no probe after the loss) |
| H2 evidence | `POST_0` unset under `set -u`; a previous case's hash reused when `SAFE` failed; `diag` ignored write failures; `@4072` and `@4096` both recorded as "data 5 bytes"; the log window cut at 200 lines | every field of a case is reset at its start and shown as `<not taken>` when absent; the record keeps the whole window; sizes are effective bytes (`@N`, `@N:C`, literal bytes not characters); the DIAG record must have exactly the calls the arguments imply (open, write/pwrite with `want` = bytes asked and `off` = offset asked, fstat, optional fsync, close), well-formed, and agree with the RESULT line, else the case is **INCONCLUSIVE**, the body stops, and `evidence=INCOMPLETE` is recorded. The probe refuses to start if `E9P_PROBE_DIAG` cannot be appended to (exit 2, nothing attempted) and exits 4 if a DIAG line fails later. A record file that cannot be written is also inconclusive | `tests/test_wdiag.sh` (H2) |
| H3 controls and correlation | a wrapper printing `RESULT ok` passed all four controls; a single forged `T118 Rerror` line gave `protocol=PASS`; preparations were unchecked and unbounded; the second 4072-byte block could equal the first | controls are judged on four sides (`client`, `protocol`, `state`, `evidence`): DIAG shows the write returned every byte and fstat/fsync/close succeeded; the wire shows an open by this probe, then Twrite segments on that fid, on the connection that negotiated, contiguous from the requested offset, within the iounit, each Rwrite with `rcount == count`, total = bytes asked; the file has the expected size and sha256 afterwards, computed independently from the reference. Preparations (`echo 0 > led`, scratch := reference) run under `timeout`, are read back, and each case starts from a verified state; a failed preparation or control stops the body. A refusal is accepted only if the first segment was answered `Rerror` with the exact text, on the fid this probe opened, at the offset asked. Fragmentation (4072 + 24) and fid-number reuse are handled (a fid counts only between its open and clunk inside the window); tags are not assumed unique. `protocol=PASS` means the server built that reply; it is not proof that the process received it, which is the `client` verdict | `tests/test_wdiag.sh` (H3: 30 hand-made windows, noop, nodiag, forged, zero-byte) |
| H4 configuration | the documented command used 8192/8192 and four connections; `msize_check` only counted a failure | see "Fixed parameters" above; `msize_check` plus the exact 8192 -> 4096 pair and the server banner (`conns=1 waiting=1`) gate the body | `tests/test_wdiag.sh` (H4 tables), `tests/test_script_e2e.sh` |
| H5 portability | `wseq` with 4294967296 on a 32-bit `off_t` wrote at offset 0 and logged 4294967296; legacy `pwrite` ignored an isolated `close` error | offsets and lengths are validated (`ERANGE`, sign, `off_t` representability, offset + length) before the file is opened; the `off` in DIAG is the `off_t` value used; `pwrite` now reports an isolated close error like `open` and `wseq` | `tests/test_wdiag.sh` (H5; runs the 32-bit build when `cc -m32` works) |

## Corrections of M002-K (audit M002-J)

| Finding | False pass reproduced before | Now |
|---|---|---|
| J1 records | the evidence directory moved away at the first probe (or replaced, or a record deleted): ten probes, **zero records, exit 0, "11 passed"** | in phase wdiag a missing, symlinked or replaced directory (identity `dev:inode` taken when created) makes the case INCONCLUSIVE and ends the body; each record is composed, written to a temporary file, read back by hash, renamed, and its end marker checked; every step's status is propagated; before any positive result `diag_verify_all 10` demands exactly ten complete records (001..010: four controls, six refusals), each with consistent evidence, and nothing else in the directory |
| J2 contradictory replies | a refused first segment followed by an Rwrite for the other 24 bytes of the same write: **PASS** | the first segment must be refused with the exact text and every later segment of the call must be refused with the same text; a success after a refusal or a different error is FAIL. Several opens in the window, a fragment on another fid, a fid clunked and reopened between fragments, or a refused first segment unlike min(len, iounit) are AMBIGUOUS: the case is INCONCLUSIVE and stops the body, never a pass |
| J3 reply types | an Rread (R117) to a Twrite passed all four controls | every exchange in the window, also the intermediate ones (walk, open, stat, clunk), must be a T/R pair of the 9P2000 table or an Rerror; Ropen, Rwrite and Rclunk sizes are checked; an Rwrite needs `rcount` |

Also: the trust gate is consulted between independent operations of a
preparation or a read (before and after the session check, the precondition
check, between the stat and the hash of a snapshot, between a preparation's write
and its read-back, after the probe and before each later read), not only between
cases. Failures of the session, of the state sampling or of the connection are
structural and end the body (`ORACLE_STRICT`); a divergence of the client or of the
server's answer is a diagnostic result and the run goes on. The DIAG record also
refuses impossible returns (`fstat`, `fsync` and `close` return 0 or -1 only);
`run_probe` uses a private directory per call and an existing DIAG entry is
removed (an entry that cannot be removed is an error); the probe refuses a DIAG
file that already has content. Fill letters are chosen so that each control really
changes the reference and differs from the other controls.

Expectations about the real v9fs that the instrument assumes and that may need
adjusting after the first run: one open fid for the whole call; the first
segment of a refused write carries min(length, iounit) bytes; a refused write may
stop after one segment, or continue with segments refused alike; fragments are
contiguous and within 4072 bytes; the clunk comes after the last fragment; Ropen
is 24 bytes, Rwrite 11, Rclunk 7. Anything else is reported as FAIL or
INCONCLUSIVE, never as a pass.

## Corrections of M002-M (audit M002-L)

* **L1, composition of a record.** A record is composed in memory, each component
  checked on its own (no pipeline whose first stage hides the failure of the last):
  the window is read twice by different tools and the two readings must agree and
  have `n1 - n0` lines; the DIAG block and the window are indented by a filter and
  by an independent shell loop and the two results must be identical, so a filter
  that consumed its input and failed, or exited 0 having dropped lines, is an
  error and not an empty section. The `end-of-record` marker is appended only
  after a successful composition. The record is written to a temporary file, read
  back by hash, renamed, and hashed again; any failure is INCONCLUSIVE, no file is
  left, and the body ends before the next preparation.
* **L2, final integrity.** For every completed record the process remembers, in
  memory and at the moment it was completed, the name, the case and the sha256 of
  the whole file. `diag_verify_all` compares the ten files with those references
  (and keeps the checks of directory identity, entry count, regular files, no
  links, ten distinct cases) before any positive result. A record replaced by
  another's content, stripped of its DIAG lines, truncated, edited, removed or
  swapped no longer verifies. The references are not computed at the end: that
  would certify content that was already wrong.
* **State change.** In phase wdiag an unexpected change of state (the sampled
  before/after difference, the post-condition command that reads something
  different, a path that exists after a refused creation) is structural: the record
  is written first, then the body ends before the next preparation. An isolated
  divergence of the client or of the server's answer with an intact state still
  does not stop the run.
* The self-test pair `h0`/`h0b` no longer depends on the random first byte of the
  reference: the 1-byte control uses a letter that differs from it.

Limits that remain. The path checks (identity, descendants) have an unavoidable
gap between the query and the use, so the bench must be exclusive; the oracle
makes the gap as short as it can. The `fsync` pairs are not repeated in reverse
order: the instrument records which call carried the error and does not infer
causality from the order. The fake-kernel tests prove the instrument's logic;
they say nothing about the kernel.

## Interactive procedure for 00i

**Blocked until 005 releases an exact SHA, the CI of that SHA is green and 00i
authorizes that SHA and exactly these operations.** Revise it again if the
interface changes. Basis: the audits
[M002-H](https://github.com/maujabur/embedded-9p/blob/6ea8b27289b0e3a9783c82ed030049d75185205e/coordination/audits/20261215-1612_codex_m002h-wdiag.md)
and
[M002-J](https://github.com/maujabur/embedded-9p/blob/b4ff0c3f4906c402da6b5fbc963e57eefffe649f/coordination/audits/20261215-1708_codex_m002j-wdiag.md).

Preconditions (stop on any failure): exclusive bench (no other 9p client,
automounter or writer: the gap between a path check and its use cannot be closed,
only made small), local trusted interactive terminal, ordinary user, a second
terminal available, kernel of M002-F A (`6.12.101+deb13-amd64`), clean source tree
at the released SHA, tools present, enough disk space, an executable volume for
`/tmp`, a work path without spaces. `/mnt/e9p` absent, or an empty directory
that is not a symlink, not a mount point and has no mount below it (record its
`dev:inode` if it exists); port 5640 free, before and after the host tests.

```bash
set -eo pipefail
test "$(id -u)" != 0 && test -t 0 || exit 1
test "$(uname -r)" = 6.12.101+deb13-amd64
read -r -p 'SHA authorized by 005 and 00i: ' sha
[[ $sha =~ ^[0-9a-f]{40}$ ]]
test "$(git rev-parse HEAD)" = "$sha"
test -z "$(git status --porcelain)"
umask 022
D=$(mktemp -d /tmp/wdiag.XXXXXXXX)
echo "$D"
base=(env -i HOME="$HOME" USER="$(id -un)" PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin LANG=C.UTF-8 TMPDIR="$D")
"${base[@]}" make BUILD="$D/check" SAN=1 test 2>&1 | tee "$D/check.log"   # includes tests/test_wdiag.sh
```

Inspect the suite output (no unexpected SKIP, no failure), repeat the mount-point
and port checks, and only then start it ONCE:

```bash
set +e
"${base[@]}" OUT="$D/run" PORT=5640 MNT=/mnt/e9p MSIZE=8192 EXPECT_NEGOTIATED=4096 \
  SERVER_ARGS='--msize 4096 --conns 1 --waiting 1' \
  tests/mount_smoke.sh -p wdiag 2>&1 | tee "$D/console.log"
codes=("${PIPESTATUS[@]}")
printf 'script=%s tee=%s\n' "${codes[@]}" | tee "$D/exit"
```

The only privileged commands the script may issue, inside itself, never by hand:

```text
sudo modprobe 9pnet_fd
sudo modprobe 9p
sudo mkdir /mnt/e9p                      (only if absent)
sudo timeout -k 2 30 mount -t 9p 127.0.0.1 /mnt/e9p -o trans=tcp,port=5640,version=9p2000,cache=none,msize=8192
timeout -k 2 20 sudo umount /mnt/e9p
timeout -k 2 20 sudo umount -f -l /mnt/e9p   (only after a plain attempt that did not remove it, same identity, no descendants)
sudo rmdir /mnt/e9p                      (only if this run created it, identity preserved)
```

No root probes, second mount point, module unload or other phases. The run stops by
itself (ABORT or INCONCLUSIVE) at the first loss of trust, configuration
divergence, invalid control, lost session, changed state, incomplete or ambiguous
record, or missing evidence directory; the operator's Ctrl-C (once) is a fallback,
not the safeguard. After any of those, or on a hang or an unexpected operation:
let the cleanup finish, do not repeat, unmount by hand or change options, and
escalate to 005. Warn 005 about any recovery, residue or inconclusive query.

Afterwards (no manual cleanup): no process of the run, no listener on 5640,
`/mnt/e9p` and its `dev:inode` restored, no descendants,
`grep -E 'ABORT|INCONCLUSIVE|WARN|RESIDUE|FAIL|gate passed' "$D/console.log"`,
then hash everything. Keep the console, exit codes, build, results, the complete
server log, hashes and the ten records (four controls and six refusals; a
positive run has all ten and says "ten complete records verified"). Keep partial
records if it aborted.

How to read it:

* `ABORT: phase wdiag: ...` before the body: not the historical configuration;
  nothing was written. Report it; do not retry with other values.
* `INCONCLUSIVE` or `ABORT: trust in the mount was lost`: stop; the evidence so far
  is preserved; escalate.
* Every case carries four verdicts, `client`, `protocol`, `state`, `evidence`.
  LED cases expect `write`/EIO with a T118 `Rerror "Invalid argument"`; scratch
  cases expect `pwrite`/ENOSPC with T118 `Rerror "No space left on device"`. A
  zero or short return always fails `client`.
* `client=FAIL` is not one thing: the process may have seen no error at all, a
  different errno, a different stage, or an error only on a later call (fstat,
  fsync, close; each is recorded separately and no causality is inferred from the
  order). A return of every byte, on its own, does not prove that the server
  accepted the data. A divergence of the client alone, with a sound session, state,
  protocol and evidence, is a **valid diagnostic result** and keeps the historical
  failure of M002-F A; it is not a defect of the run.
* A `protocol=PASS` means the server built that reply, not that the process got it.
* Only the absence of any error across the complete sequence allows saying that no
  errno was observed up to `close`.
* Only a real v9fs can show how the kernel segments a write, when it clunks and
  how it propagates the error; the instrument's expectations about it are listed in
  "Corrections of M002-K" and may need adjusting after the first run.
* No conclusion about the kernel follows from this run alone.

## Not part of this trial

Comparing a single call with Bash/`dd` under tracing (`strace`), a different
kernel or mount options, and reproducing outside this host for the 9p/netfs
maintainers all need their own authorization and review (diagnosis, "Proposta a
005"). Nothing here claims that the kernel is at fault: the diagnosis names it as
the main hypothesis, from static reading of the sources, not from observation.

## Tests that exist now (unprivileged)

M002-I: `tests/test_wdiag.sh` (H1-H5 counterexamples of the audit and their
positive twins; hand-made log windows; 32-bit probe when available),
`tests/fake_kernel_probe.sh` (test double used by `tests/test_script_e2e.sh` to run
the whole wdiag body without a mount), `tests/errno_probe_closefail.c` (a probe
whose `close` fails). Earlier:

`tests/test_errno_oracle.sh` (verdicts, zero-byte return, SAFE, records without
payload, `wseq` on `/dev/full` and `/dev/null`, usage errors),
`tests/test_tcp.c` (`test_log_correlation`: tag/fid/offset/count present, payload
absent, historical text intact), `tests/test_script_e2e.sh` (phase `wdiag` runs
its lifecycle and, on a plain directory where nothing can be refused, fails every
refusal case with three separate verdicts and ten records).
